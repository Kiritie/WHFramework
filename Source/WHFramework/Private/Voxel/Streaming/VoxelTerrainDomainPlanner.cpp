#include "Voxel/Streaming/VoxelTerrainDomainPlanner.h"

#include "Voxel/Rendering/VoxelCoarseFootprint.h"
#include "Voxel/Rendering/VoxelCoverageIndex.h"
#include "Voxel/Rendering/VoxelCoveragePartition.h"
#include "Voxel/Rendering/VoxelTerrainStagePlanner.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

void FVoxelTerrainDomainPlanner::BindResources(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer)
{
	if (Stages[0].Resources.Get() != &InResources.Get() || Stages[0].Consumer != InConsumer) bCapacityBlocked = false;
	for (auto& Stage : Stages)
	{
		if (Stage.Resources.Get() != &InResources.Get() || Stage.Consumer != InConsumer)
		{ Stage.bCapacityBlocked = false; Stage.bTerminalAttempt = false; Stage.TerminalSources.Reset(); Stage.TerminalPredecessor.Reset(); }
		Stage.Resources = InResources;
		Stage.Consumer = InConsumer;
	}
}

bool FVoxelTerrainDomainPlanner::ApplySourceDelta(const EVoxelTerrainRepresentation InRepresentation,
	TConstArrayView<FVoxelTerrainStageSource> InSources, FString& OutError)
{
	const int32 Stage = VoxelStreamingGeometry::CoarseStageIndex(InRepresentation);
	if (Stage < 0 || Stage >= VoxelStreamingGeometry::CoarseStageCount) { OutError = TEXT("Invalid coarse domain"); return false; }
	const auto SameSource = [](const FVoxelTerrainStageSource& Left, const FVoxelTerrainStageSource& Right)
	{
		return Left.Source.Id == Right.Source.Id && Left.Source.Center == Right.Source.Center &&
			Left.Source.VerticalFovDegrees == Right.Source.VerticalFovDegrees &&
			Left.Source.ViewportHeightPixels == Right.Source.ViewportHeightPixels &&
			Left.Source.GetSchedulingPriority() == Right.Source.GetSchedulingPriority() &&
			Left.OuterRadiusCells == Right.OuterRadiusCells && Left.InnerRadiusCells == Right.InnerRadiusCells &&
			Left.VerticalHalfExtentCells == Right.VerticalHalfExtentCells && Left.MinimumSamplingDistanceCells == Right.MinimumSamplingDistanceCells &&
			Left.bClipColumnPagesToOuterDisk == Right.bClipColumnPagesToOuterDisk;
	};
	bool bSameSources = Sources[Stage] && Sources[Stage]->Values.Num() == InSources.Num();
	for (int32 Index = 0; bSameSources && Index < InSources.Num(); ++Index)
		bSameSources = SameSource(Sources[Stage]->Values[Index], InSources[Index]);
	if (bSameSources) { Stages[Stage].SourceInputs = Sources[Stage]; OutError.Reset(); return true; }
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelTerrainDomainSourceBatch>() +
		VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelTerrainStageSource, FDefaultAllocator>(InSources.Num());
	TSharedPtr<FVoxelTerrainDomainSourceBatch, ESPMode::ThreadSafe> Candidate;
	if (Stages[Stage].Resources)
	{
		const uint64 BeforeAdmission = Stages[Stage].Resources->ReleaseVersionExcludingOwner(Stages[Stage].Consumer);
		uint64 Input = AdditionalRequiredInput; int32 Count = AdditionalRequiredCount;
		if (!AccumulateRetainedInput(*Stages[Stage].Resources, nullptr, {}, -1, Input, Count))
		{ OutError = TEXT("CapacityUnachievable: coarse source retained input"); return false; }
		const auto Admission = Stages[Stage].Resources->TryAcquire(Stages[Stage].Consumer,
			EVoxelTerrainResourcePool::Input, Bytes, Lease, 0, Input, Count);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			Stages[Stage].bCapacityBlocked = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked;
			Stages[Stage].RetryCapacityVersion = BeforeAdmission;
			OutError = Stages[Stage].bCapacityBlocked ? TEXT("CapacityBlocked: coarse source inputs") : TEXT("CapacityUnachievable: coarse source inputs");
			return false;
		}
		Candidate = VoxelBoundedAllocation::MakeWorkerShared<FVoxelTerrainDomainSourceBatch>(Lease);
	}
	else Candidate = MakeShared<FVoxelTerrainDomainSourceBatch, ESPMode::ThreadSafe>();
	Candidate->Lease = MoveTemp(Lease); Candidate->Values.Reserve(InSources.Num()); Candidate->Values.Append(InSources);
	Sources[Stage] = MoveTemp(Candidate);
	Stages[Stage].SourceInputs = Sources[Stage];
	Stages[Stage].bCapacityBlocked = false;
	OutError.Reset();
	return true;
}

bool FVoxelTerrainDomainPlanner::AdvanceDirtyRoots(const EVoxelTerrainRepresentation InRepresentation, const uint8 InMaximumLevel,
	const int32 InMaximumSamples, const int32 InMinZ, const int32 InMaxZ, const double InTargetPixels,
	const uint64 InGenerator, const uint64 InMaterial, FVoxelTerrainStagePlan& OutPlan, FString& OutError,
	const FVoxelCoverageIndex* InPredecessor, const FVoxelTerrainPageCostLimits& InLimits, const bool bExportPages)
{
	const int32 Stage = VoxelStreamingGeometry::CoarseStageIndex(InRepresentation);
	if (Stage < 0 || Stage >= VoxelStreamingGeometry::CoarseStageCount || !Sources[Stage]) { OutError = TEXT("Missing frozen coarse source delta"); return false; }
	OutPlan.RetainedInputBytes = AdditionalRequiredInput; OutPlan.RetainedWorkingBytes = AdditionalRequiredWorking;
	OutPlan.RetainedLeaseCount = AdditionalRequiredCount;
	if (Stages[Stage].Resources && !AccumulateRetainedInput(*Stages[Stage].Resources, nullptr, {}, Stage,
		OutPlan.RetainedInputBytes, OutPlan.RetainedLeaseCount))
	{ OutError = TEXT("CapacityUnachievable: coarse stage frozen root union"); return false; }
	Stages[Stage].bExternalCoverageFloor = true;
	ON_SCOPE_EXIT { Stages[Stage].bExternalCoverageFloor = false; };
	const EVoxelTerrainStageExport Export = !bExportPages ? EVoxelTerrainStageExport::CacheOnly :
		(PrefixAppliedVersions[Stage] != Stages[Stage].GetOutputVersion() ? EVoxelTerrainStageExport::Always : EVoxelTerrainStageExport::WhenChanged);
	return FVoxelTerrainStagePlanner::AdvanceDirtyRoots(InRepresentation, InMaximumLevel, InMaximumSamples,
		InMinZ, InMaxZ, InTargetPixels, InGenerator, InMaterial, OutPlan, OutError, InPredecessor, InLimits, Stages[Stage], 64, Export);
}

void FVoxelTerrainDomainPlanner::Reset()
{
	FinePredecessor.Reset();
	for (auto& Predecessor : Predecessors) Predecessor.Reset();
	for (auto& Version : PrefixAppliedVersions) Version = 0;
	for (auto& Source : Sources) Source.Reset();
	for (auto& Stage : Stages) Stage = {};
	bCapacityBlocked = false;
	RetryCapacityVersion = 0;
}

bool FVoxelTerrainDomainPlanner::HasPendingWork() const
{
	if (bCapacityBlocked) return true;
	for (const auto& Stage : Stages) if (Stage.HasPendingWork()) return true;
	return false;
}

bool FVoxelTerrainDomainPlanner::HasRetryReady() const
{
	if (bCapacityBlocked && Stages[0].Resources)
	{
		uint64 Version = 0;
		return Stages[0].Resources->TryGetReleaseVersionExcludingOwner(Stages[0].Consumer, Version) && Version > RetryCapacityVersion;
	}
	for (const auto& Stage : Stages)
		if (Stage.IsRetryReady() || (Stage.HasPendingWork() && !Stage.bCapacityBlocked)) return true;
	return false;
}

bool FVoxelTerrainDomainPlanner::AccumulateRetainedInput(const FVoxelTerrainResources& InResources,
	const FVoxelTerrainDomainPlanner* InOther, TConstArrayView<uint64> InExcludedSerials, const int32 InSkipStage,
	uint64& InOutBytes, int32& InOutLeaseCount) const
{
	const FVoxelCoverageIndex* Coverage[32] = {&FinePredecessor, InOther ? &InOther->FinePredecessor : nullptr};
	int32 CoverageCount = 2;
	for (int32 Stage = 0; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
	{
		Coverage[CoverageCount++] = &Predecessors[Stage];
		if (InOther) Coverage[CoverageCount++] = &InOther->Predecessors[Stage];
	}
	for (int32 Stage = 0; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
	{
		if (Stage != InSkipStage && !Stages[Stage].AccumulateRetainedInput(InResources,
			InOther ? &InOther->Stages[Stage] : nullptr, InExcludedSerials, InOutBytes, InOutLeaseCount, false)) return false;
		const auto AddCoverage = [&](const FVoxelCoverageIndex& Index)
		{ check(CoverageCount < UE_ARRAY_COUNT(Coverage)); Coverage[CoverageCount++] = &Index; };
		Stages[Stage].VisitRetainedCoverage(AddCoverage);
		if (InOther) InOther->Stages[Stage].VisitRetainedCoverage(AddCoverage);
	}
	return FVoxelCoverageIndex::AccumulateRetainedInputs(InResources, MakeArrayView(Coverage, CoverageCount),
		InExcludedSerials, InOutBytes, InOutLeaseCount);
}

namespace
{
	VoxelCoarseFootprint::EOwnership GetSurfaceDiskOwnership(const FVoxelTerrainSpatialKey& InKey,
		TConstArrayView<FVoxelTerrainStageSource> InSources)
	{
		return VoxelCoarseFootprint::Classify(InKey, InSources, [](const FVoxelTerrainStageSource& Stage)
		{
			return VoxelCoarseFootprint::FDisk{{Stage.Source.Center.X, Stage.Source.Center.Y}, Stage.OuterRadiusCells};
		});
	}

	FVoxelTerrainSpatialKey CoarseParent(const FVoxelTerrainSpatialKey& InKey)
	{
		return {InKey.Representation, FIntVector(int32(VoxelStreamingGeometry::FloorDivide(InKey.Coordinate.X, 2)),
			int32(VoxelStreamingGeometry::FloorDivide(InKey.Coordinate.Y, 2)), 0), uint8(InKey.Level + 1)};
	}

	struct FDomainSourceSideUpdate
	{
		FGuid Source;
		int32 Stage = 0;
		int32 SideCells = 0;
	};

	struct FDomainCompositionFloor
	{
		bool Add(const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& Lease,
			const FVoxelTerrainResources& Resources)
		{
			if (!Lease || !Lease->IsOwnedBy(Resources)) return true;
			for (int32 Index = 0; Index < LeaseCount; ++Index) if (Leases[Index] == Lease.Get()) return true;
			check(LeaseCount < UE_ARRAY_COUNT(Leases));
			const uint64 Input = Lease->GetPool() == EVoxelTerrainResourcePool::Input ? Lease->Bytes() : 0;
			if (Input > MAX_uint64 - Bytes) return false;
			Bytes += Input;
			if (Lease->GetPool() == EVoxelTerrainResourcePool::Working) WorkingBytes += Lease->Bytes();
			Leases[LeaseCount++] = Lease.Get();
			return true;
		}
		uint64 Bytes = 0;
		uint64 WorkingBytes = 0;
		int32 LeaseCount = 0;
		const FVoxelTerrainResourceLease* Leases[18] = {};
	};

	bool IntersectsSource(const FVoxelTerrainGeometry& InGeometry, const FVoxelTerrainStageSource& InSource)
	{
		FIntVector Min, Max;
		if (!InGeometry.Key.TryBounds(InGeometry.WorldMinZ, InGeometry.WorldMaxZ, Min, Max)) return false;
		const auto& Center = InSource.Source.Center;
		const double X = Center.X - FMath::Clamp(Center.X, Min.X, Max.X);
		const double Y = Center.Y - FMath::Clamp(Center.Y, Min.Y, Max.Y);
		return X * X + Y * Y <= FMath::Square(double(InSource.OuterRadiusCells)) &&
			(InGeometry.Key.IsColumn() || (Max.Z > int64(Center.Z) - InSource.VerticalHalfExtentCells && Min.Z <= int64(Center.Z) + InSource.VerticalHalfExtentCells));
	}

}

bool FVoxelTerrainDomainPlanner::Build(TConstArrayView<FVoxelStreamingSource> InSources, const FVoxelWorldManifest& InManifest,
	const FVoxelViewSettings& InSettings, FVoxelInterestSet& InOutInterest, FString& OutError, FVoxelTerrainDomainPlanner* InPersistent)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TerrainDomainBuild);
	check(InOutInterest.FinePagePlan);
	const auto Resources = InPersistent ? InPersistent->Stages[0].Resources : nullptr;
	const auto Consumer = InPersistent ? InPersistent->Stages[0].Consumer : FVoxelGenerationConsumerKey{};
	if (InPersistent && InPersistent->bCapacityBlocked && !InPersistent->HasRetryReady())
	{
		OutError = TEXT("CapacityBlocked: coarse composition awaiting external release");
		return false;
	}
	const uint64 BeforeBuild = Resources ? Resources->ReleaseVersionExcludingOwner(Consumer) : 0;
	FVoxelTerrainDomainPlanner CandidatePlanner = InPersistent ? *InPersistent : FVoxelTerrainDomainPlanner();
	bool bComplete = false;
	ON_SCOPE_EXIT
	{
		CandidatePlanner.FinePredecessor.SetAdditionalRequiredInput(0, 0);
		for (auto& Prefix : CandidatePlanner.Predecessors) Prefix.SetAdditionalRequiredInput(0, 0);
		if (!bComplete && InPersistent)
		{
			CandidatePlanner.AdditionalRequiredInput = CandidatePlanner.AdditionalRequiredWorking = 0;
			CandidatePlanner.AdditionalRequiredCount = 0;
			CandidatePlanner.bCapacityBlocked = OutError.StartsWith(TEXT("CapacityBlocked"));
			CandidatePlanner.RetryCapacityVersion = BeforeBuild;
			*InPersistent = MoveTemp(CandidatePlanner);
		}
	};
	if (int64(InSources.Num()) * VoxelStreamingGeometry::CoarseStageCount > MAX_int32)
	{
		OutError = TEXT("CapacityUnachievable: coarse source composition count");
		return false;
	}
	FDomainCompositionFloor InterestFloor;
	if (Resources)
	{
		bool bValid = InterestFloor.Add(InOutInterest.DemandLease, *Resources) && InterestFloor.Add(InOutInterest.CompositionLease, *Resources) &&
			InterestFloor.Add(InOutInterest.CopyLease, *Resources) && InterestFloor.Add(InOutInterest.FinalizationLease, *Resources) &&
			InterestFloor.Add(InOutInterest.CoarseCompositionLease, *Resources);
		for (int32 Stage = 0; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
		{
			bValid &= InterestFloor.Add(InOutInterest.CoarsePlanLeases[Stage], *Resources);
		}
		if (!bValid) { OutError = TEXT("CapacityUnachievable: coarse retained original inputs"); return false; }
	}
	const auto BindGraphFloor = [&](FDomainCompositionFloor& Floor, const int32 SkipStage = -1)
	{
		if (!Resources) return true;
		uint64 Excluded[18] = {};
		for (int32 I = 0; I < Floor.LeaseCount; ++I) Excluded[I] = Floor.Leases[I]->Serial();
		return CandidatePlanner.AccumulateRetainedInput(*Resources, InPersistent, MakeArrayView(Excluded, Floor.LeaseCount),
			SkipStage, Floor.Bytes, Floor.LeaseCount);
	};
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> SourceScratch;
	TArray<FDomainSourceSideUpdate> SourceSideUpdates;
	const uint64 SourceBytes = FMath::Max<uint64>(1,
		VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelTerrainStageSource, FDefaultAllocator>(InSources.Num()) +
		VoxelGenerationAllocation::Private::ArrayReserveBytes<FDomainSourceSideUpdate, FDefaultAllocator>(InSources.Num() * VoxelStreamingGeometry::CoarseStageCount));
	if (Resources)
	{
		const uint64 Limit = Resources->Snapshot().Limits.WorkingBytes;
		if (SourceBytes > Limit || InterestFloor.WorkingBytes > Limit - SourceBytes)
		{ OutError = TEXT("CapacityUnachievable: coarse Source retained Working peak"); return false; }
		FDomainCompositionFloor Floor = InterestFloor;
		if (!BindGraphFloor(Floor)) { OutError = TEXT("CapacityUnachievable: coarse Source frozen cache input"); return false; }
		const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Working, SourceBytes, SourceScratch,
			0, Floor.Bytes, Floor.LeaseCount);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: coarse Source scratch") :
				TEXT("CapacityUnachievable: coarse Source scratch");
			return false;
		}
	}
	SourceSideUpdates.Reserve(InSources.Num() * VoxelStreamingGeometry::CoarseStageCount);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CompositionLease;
	TMap<FVoxelTerrainSpatialKey, FVoxelTerrainGeometry> Geometry;
	TSet<FVoxelTerrainSpatialKey> ResolutionFloor;
	TSet<FVoxelSurfaceTileKey> Surface;
	TSet<FVoxelMacroTileKey> Macro;
	const auto ReserveOutput = [&](const int64 InGeometryRows, const int64 InFloorRows,
		const int64 InSurfaceRows, const int64 InMacroRows)
	{
		if (InGeometryRows > MAX_int32 || InFloorRows > MAX_int32 ||
			InSurfaceRows > MAX_int32 || InMacroRows > MAX_int32)
		{ OutError = TEXT("Oversized: coarse composed output rows"); return false; }
		const uint64 NewParts[] = {
			VoxelGenerationAllocation::Private::SetReserveBytes<TPair<FVoxelTerrainSpatialKey, FVoxelTerrainGeometry>>(Geometry, int32(InGeometryRows)),
			VoxelGenerationAllocation::Private::SetReserveBytes<FVoxelTerrainSpatialKey>(ResolutionFloor, int32(InFloorRows)),
			VoxelGenerationAllocation::Private::SetReserveBytes<FVoxelSurfaceTileKey>(Surface, int32(InSurfaceRows)),
			VoxelGenerationAllocation::Private::SetReserveBytes<FVoxelMacroTileKey>(Macro, int32(InMacroRows))};
		uint64 NewBytes = 0;
		for (const uint64 Part : NewParts)
		{
			if (Part == MAX_uint64 || Part > MAX_uint64 - NewBytes)
			{ OutError = TEXT("CapacityUnachievable: coarse composed allocator capacity"); return false; }
			NewBytes += Part;
		}
		if (NewBytes == 0) return true;
		if (Resources)
		{
			FDomainCompositionFloor Floor = InterestFloor;
			if (!Floor.Add(SourceScratch, *Resources) || !BindGraphFloor(Floor))
			{ OutError = TEXT("CapacityUnachievable: coarse composition retained input"); return false; }
			const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, NewBytes, CompositionLease, 0, Floor.Bytes, Floor.LeaseCount);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: coarse composed allocation peak") :
					TEXT("CapacityUnachievable: coarse composed allocation peak");
				return false;
			}
		}
		Geometry.Reserve(int32(InGeometryRows)); ResolutionFloor.Reserve(int32(InFloorRows));
		Surface.Reserve(int32(InSurfaceRows)); Macro.Reserve(int32(InMacroRows));
		if (Resources)
		{
			const uint64 Actual = VoxelGenerationAllocation::AllocatedBytes(Geometry) + VoxelGenerationAllocation::AllocatedBytes(ResolutionFloor) +
				VoxelGenerationAllocation::AllocatedBytes(Surface) + VoxelGenerationAllocation::AllocatedBytes(Macro);
			check(Actual <= NewBytes);
			const bool bResized = CompositionLease->Resize(FMath::Max<uint64>(1, Actual));
			check(bResized);
		}
		return true;
	};
	const FVoxelCoverageIndex OldFinePredecessor = CandidatePlanner.FinePredecessor;
	if (Resources)
	{
		CandidatePlanner.FinePredecessor.BindResources(Resources.ToSharedRef(), Consumer);
		for (auto& Prefix : CandidatePlanner.Predecessors) Prefix.BindResources(Resources.ToSharedRef(), Consumer);
	}
	const auto PrepareCoverageFloor = [&](FVoxelCoverageIndex& Index)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TerrainDomainCoverageFloor);
		if (!Resources) return true;
		FDomainCompositionFloor Floor = InterestFloor;
		if (!Floor.Add(SourceScratch, *Resources) || !BindGraphFloor(Floor))
		{ OutError = TEXT("CapacityUnachievable: coarse predecessor external retained floor"); return false; }
		uint64 OwnBytes = 0; int32 OwnCount = 0;
		if (!Index.AccumulateRetainedInput(*Resources, nullptr, {}, OwnBytes, OwnCount) || OwnBytes > Floor.Bytes || OwnCount > Floor.LeaseCount)
		{ OutError = TEXT("CapacityUnachievable: coarse predecessor own root floor"); return false; }
		Index.SetAdditionalRequiredInput(Floor.Bytes - OwnBytes, Floor.LeaseCount - OwnCount);
		return true;
	};
	// 冻结旧根后遍历删除；更新保持局部 COW，不改工作线程已持有的前驱事实。
	bool FineReady = true;
	OldFinePredecessor.AnyRecord(FIntVector(MIN_int32), FIntVector(MAX_int32), [&](const FVoxelCoverageRecord& Record)
	{
		const FVoxelFineShardKey Shard{Record.Min, int32(Record.Geometry.Key.SideCells())};
		const auto* Demand = InOutInterest.FineShardDemands.Find(Shard);
		if (Demand && !Demand->bCollisionOnly) return false;
		FineReady = PrepareCoverageFloor(CandidatePlanner.FinePredecessor) && CandidatePlanner.FinePredecessor.Remove(Record.Geometry.Key, OutError);
		return !FineReady;
	});
	if (!FineReady) return false;
	for (const auto& Pair : InOutInterest.FineShardDemands)
	{
		if (Pair.Value.bCollisionOnly) continue;
		const auto& Shard = Pair.Key;
		const FVoxelTerrainSpatialKey Key{EVoxelTerrainRepresentation::Fine, Shard.Min / Shard.SideCells,
			uint8(FMath::FloorLog2(uint32(Shard.SideCells / 16)))};
		FVoxelCoverageRecord Record;
		Record.Geometry = {Key, 1, InManifest.Settings.MinZ, InManifest.Settings.MaxZ, InManifest.BaseSampleHash, InManifest.RegistryHash};
		if (!Key.TryBounds(InManifest.Settings.MinZ, InManifest.Settings.MaxZ, Record.Min, Record.Max)) return false;
		if (CandidatePlanner.FinePredecessor.HasMatchingRecord(Record)) continue;
		if (!PrepareCoverageFloor(CandidatePlanner.FinePredecessor) || !CandidatePlanner.FinePredecessor.Upsert(Record, OutError)) return false;
	}
	CandidatePlanner.FinePredecessor.SetAdditionalRequiredInput(0, 0);
	CandidatePlanner.Predecessors[0] = CandidatePlanner.FinePredecessor;
	for (int32 Stage = 1; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
	{
		// 宏观层前驱共享旧近景根时，直接获取更新后的根。
		if (CandidatePlanner.Predecessors[Stage].SharesRootWith(OldFinePredecessor) ||
			CandidatePlanner.Predecessors[Stage].NumRecords() == 0)
		{
			CandidatePlanner.Predecessors[Stage] = CandidatePlanner.FinePredecessor;
			continue;
		}
		bool Ready = true;
		CandidatePlanner.FinePredecessor.VisitChangedRecords(OldFinePredecessor, [&](const auto* Now, const auto* Old)
		{
			if (!Ready) return;
			auto& Prefix = CandidatePlanner.Predecessors[Stage];
			Ready = PrepareCoverageFloor(Prefix) && (Now ? Prefix.Upsert(*Now, OutError) : Prefix.Remove(Old->Geometry.Key, OutError));
		});
		CandidatePlanner.Predecessors[Stage].SetAdditionalRequiredInput(0, 0);
		if (!Ready) return false;
	}
	const auto AddCoverage = [&](const EVoxelTerrainRepresentation Representation, const FVoxelTerrainStageCache& StageCache,
		TConstArrayView<FVoxelTerrainStageSource> StageSources)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TerrainDomainAddCoverage);
		const int32 FirstStage = VoxelStreamingGeometry::CoarseStageIndex(Representation) + 1;
		for (int32 Stage = FirstStage; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
		{
			auto& Prefix = CandidatePlanner.Predecessors[Stage];
			const FVoxelCoverageIndex Old = Prefix;
			bool Ready = true;
			Old.AnyRecord(FIntVector(MIN_int32), FIntVector(MAX_int32), [&](const FVoxelCoverageRecord& Record)
			{
				const auto& Key = Record.Geometry.Key;
				if (Key.Representation != Representation) return false;
				const FVoxelTerrainGeometry* Page = StageCache.FindPageAt(Representation, Record.Min);
				if (Page && Page->Key.Level >= Key.Level && GetSurfaceDiskOwnership(Key, StageSources) == VoxelCoarseFootprint::EOwnership::Full &&
					(Page->Key == Key || GetSurfaceDiskOwnership(CoarseParent(Key), StageSources) != VoxelCoarseFootprint::EOwnership::Full)) return false;
				Ready = PrepareCoverageFloor(Prefix) && Prefix.Remove(Key, OutError);
				return !Ready;
			});
			if (!Ready) return false;
			if (!StageCache.VisitPages([&](const FVoxelTerrainGeometry& Page, bool)
			{
				// A page is the mesh/build unit. Only its owned XY footprint can exclude the next stage.
				const auto AddOwned = [&](auto&& Self, const FVoxelTerrainSpatialKey& Key) -> bool
				{
					const auto Ownership = GetSurfaceDiskOwnership(Key, StageSources);
					if (Ownership == VoxelCoarseFootprint::EOwnership::Outside) return true;
					if (Ownership == VoxelCoarseFootprint::EOwnership::Partial)
					{
						check(Key.Level > 0);
						for (int32 Child = 0; Child < 4; ++Child)
						{
							if (!Self(Self, VoxelCoarseFootprint::Child(Key, Child))) return false;
						}
						return true;
					}
					FVoxelCoverageRecord Record;
					Record.Geometry = Page;
					Record.Geometry.Key = Key;
					Record.Geometry.SampleStepCells = FMath::Min(Record.Geometry.SampleStepCells, int32(Key.SideCells()));
					if (!Key.TryBounds(Record.Geometry.WorldMinZ, Record.Geometry.WorldMaxZ, Record.Min, Record.Max)) return false;
					return Prefix.HasMatchingRecord(Record) ||
						(PrepareCoverageFloor(Prefix) && Prefix.Upsert(Record, OutError));
				};
				return AddOwned(AddOwned, Page.Key);
			})) return false;
			Prefix.SetAdditionalRequiredInput(0, 0);
		}
		return true;
	};

	for (const EVoxelTerrainRepresentation Representation :
		{EVoxelTerrainRepresentation::Surface, EVoxelTerrainRepresentation::Macro})
	{
		const bool bSurface = Representation == EVoxelTerrainRepresentation::Surface;
		const int32 StageIndex = VoxelStreamingGeometry::CoarseStageIndex(Representation);
		TArray<FVoxelTerrainStageSource> Sources;
		Sources.Reserve(InSources.Num());

		for (const FVoxelStreamingSource& InputSource : InSources)
		{
			if (!InputSource.Has(EVoxelStreamingCapability::WorldVisual)) continue;
			if ((bSurface ? InputSource.View.SurfaceRadiusCells : InputSource.View.MacroRadiusCells) <= 0) continue;

			FVoxelStreamingSource Source = InputSource;
			const auto* Accepted = InOutInterest.Sources.Find(Source.Id);
			Source.Center = Accepted && Accepted->bHasStageCenters ? Accepted->StageCenters[StageIndex] : Source.GetLayoutCenter();

			const FVoxelResolvedViewRanges Ranges = VoxelViewLod::ResolveViewRanges(Source);
			const int32 PreviousOuter = Source.View.SurfaceRadiusCells > 0 ? Ranges.Surface : Ranges.Fine;
			const int32 Inner = bSurface ? 0 : PreviousOuter;
			const int32 Outer = bSurface ? Ranges.Surface : Ranges.Macro;
			if (Outer <= Inner) continue;

			const int32 SamplingFloor = bSurface
				? (Source.Has(EVoxelStreamingCapability::FineVisual) ? Ranges.Fine : 0)
				: PreviousOuter;
			// Predecessor ownership supplies the inner cutout. Stage centers can move independently.
			Sources.Add({Source, Outer, MAX_int32 / 2, 0, FMath::Min(Outer, SamplingFloor), true});
		}

		const uint8 Maximum = bSurface ? InSettings.Lod.MaximumSurfaceSpatialLevel : InSettings.Lod.MaximumMacroSpatialLevel;
		const int32 MaximumSamplesPerAxis = InSettings.Lod.MaximumHeightfieldSamplesPerAxis;

		FVoxelTerrainStagePlan Plan;
		const FVoxelTerrainPageCostLimits Limits{uint64(InSettings.Lod.MaximumPageEstimatedTriangles),
			uint64(InSettings.Lod.MaximumPageEstimatedMeshMegabytes) * 1024 * 1024, InSettings.Lod.MaximumPageEstimatedBuildMilliseconds};
		if (InPersistent)
		{
			FDomainCompositionFloor Floor = InterestFloor;
			if (Resources && !Floor.Add(SourceScratch, *Resources))
			{ OutError = TEXT("CapacityUnachievable: coarse caller floor"); return false; }
			CandidatePlanner.AdditionalRequiredInput = Floor.Bytes; CandidatePlanner.AdditionalRequiredWorking = Floor.WorkingBytes;
			CandidatePlanner.AdditionalRequiredCount = Floor.LeaseCount;
		}
		if (!CandidatePlanner.ApplySourceDelta(Representation, Sources, OutError)) return false;
		while (!CandidatePlanner.AdvanceDirtyRoots(Representation, Maximum, MaximumSamplesPerAxis, InManifest.Settings.MinZ, InManifest.Settings.MaxZ,
			InSettings.Lod.TargetScreenErrorPixels, InManifest.BaseSampleHash, InManifest.RegistryHash, Plan, OutError, &CandidatePlanner.Predecessors[StageIndex],
			Limits, false))
		{
			if (InPersistent || !OutError.StartsWith(TEXT("PlanningPending"))) return false;
		}

		const auto& Cache = CandidatePlanner.Stages[StageIndex];
		if (CandidatePlanner.PrefixAppliedVersions[StageIndex] != Cache.GetOutputVersion())
		{
			if (!AddCoverage(Representation, Cache, Sources)) return false;
			CandidatePlanner.PrefixAppliedVersions[StageIndex] = Cache.GetOutputVersion();
		}
	}

	const auto SurfaceCounts = CandidatePlanner.Stages[VoxelStreamingGeometry::CoarseStageIndex(EVoxelTerrainRepresentation::Surface)].GetOutputCounts();
	const auto MacroCounts = CandidatePlanner.Stages[VoxelStreamingGeometry::CoarseStageIndex(EVoxelTerrainRepresentation::Macro)].GetOutputCounts();
	if (!ReserveOutput(InOutInterest.FinePagePlan->Pages.Num() + SurfaceCounts.Pages + MacroCounts.Pages,
		SurfaceCounts.ResolutionFloorPages + MacroCounts.ResolutionFloorPages, SurfaceCounts.Pages, MacroCounts.Pages)) return false;
	for (const FVoxelFinePageKey& Page : InOutInterest.FinePagePlan->Pages)
	{
		const FVoxelTerrainSpatialKey Key{EVoxelTerrainRepresentation::Fine, Page.Coordinate, Page.Level};
		Geometry.Add(Key, {Key, 1, InManifest.Settings.MinZ, InManifest.Settings.MaxZ, InManifest.BaseSampleHash, InManifest.RegistryHash});
	}
	for (const EVoxelTerrainRepresentation Representation : {EVoxelTerrainRepresentation::Surface, EVoxelTerrainRepresentation::Macro})
	{
		const int32 Stage = VoxelStreamingGeometry::CoarseStageIndex(Representation);
		const auto& StageSources = CandidatePlanner.Sources[Stage]->Values;
		const int32 FirstUpdate = SourceSideUpdates.Num();
		for (const FVoxelTerrainStageSource& StageSource : StageSources)
		{
			if (!InOutInterest.Sources.Contains(StageSource.Source.Id))
			{
				OutError = TEXT("Missing accepted coarse Source input");
				return false;
			}
			SourceSideUpdates.Add({StageSource.Source.Id, Stage, MAX_int32});
		}
		CandidatePlanner.Stages[Stage].VisitPages([&](const FVoxelTerrainGeometry& Page, const bool bFloor)
		{
			const auto& Key = Page.Key;
			Geometry.Add(Key, Page);
			if (bFloor) ResolutionFloor.Add(Key);
			if (Representation == EVoxelTerrainRepresentation::Surface)
				Surface.Add({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
			else Macro.Add({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
			const int32 Side = int32(Key.SideCells());
			for (int32 I = 0; I < StageSources.Num(); ++I)
			{
				int32& Minimum = SourceSideUpdates[FirstUpdate + I].SideCells;
				if (Side < Minimum && IntersectsSource(Page, StageSources[I])) Minimum = Side;
			}
			return true;
		});
	}

	// 旧正文全部退场以后，才允许释放其独立组合租约。
	const auto PreviousCompositionLease = InOutInterest.CoarseCompositionLease;
	InOutInterest.Surface = MoveTemp(Surface);
	InOutInterest.Macro = MoveTemp(Macro);
	InOutInterest.Geometry = MoveTemp(Geometry);
	InOutInterest.ResolutionFloorPages = MoveTemp(ResolutionFloor);
	InOutInterest.CoarseFailedRootCount = SurfaceCounts.FailedRoots + MacroCounts.FailedRoots;
	InOutInterest.CoarseCompositionLease = MoveTemp(CompositionLease);
	for (const auto& Update : SourceSideUpdates)
		InOutInterest.Sources.FindChecked(Update.Source).FirstSideCells[Update.Stage] =
			Update.SideCells == MAX_int32 ? VoxelStreamingGeometry::SpatialBaseSideCells : Update.SideCells;
	if (InPersistent)
	{
		CandidatePlanner.bCapacityBlocked = false;
		CandidatePlanner.AdditionalRequiredInput = CandidatePlanner.AdditionalRequiredWorking = 0;
		CandidatePlanner.AdditionalRequiredCount = 0;
		*InPersistent = MoveTemp(CandidatePlanner);
	}
	OutError.Reset();
	bComplete = true;
	return true;
}
