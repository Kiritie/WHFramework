#include "Voxel/Streaming/VoxelInterestManager.h"

#include "Algo/AllOf.h"
#include "Voxel/Collision/VoxelCollisionGroup.h"

#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Rendering/VoxelMacroTerrain.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Rendering/VoxelCoverageIndex.h"
#include "Voxel/Rendering/VoxelFinePage.h"
#include "Voxel/Streaming/VoxelTerrainDomainPlanner.h"
#include "Voxel/Task/VoxelTerrainPriority.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"

const FVoxelTerrainGeometry* FVoxelInterestSet::FindGeometry(const FVoxelSurfaceTileKey& InKey) const
{
	return Geometry.Find({EVoxelTerrainRepresentation::Surface, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level});
}

const FVoxelTerrainGeometry* FVoxelInterestSet::FindGeometry(const FVoxelMacroTileKey& InKey) const
{
	return Geometry.Find({EVoxelTerrainRepresentation::Macro, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level});
}

namespace
{
	constexpr int32 InterestSectionSide = VoxelBlock::Size;

	bool IsFineEntryAhead(const FVoxelStreamingSource& InSource, const FVoxelFineResidency& InResidency,
		const FVoxelFineShardKey& InShard)
	{
		const auto& Current = InResidency.GetCurrent();
		const auto& Pending = InResidency.GetPending();
		const auto& Previous = InResidency.GetPreviousMovementWindowBounds();
		if (!Pending.IsSet() && !Previous.IsSet())
		{
			return false;
		}
		const auto& EntryWindow = Pending.IsSet() ? *Pending : Current;
		const auto& PreviousBounds = Pending.IsSet() ? Current.Bounds : *Previous;
		const FVoxelGenerationBounds Bounds = InShard.Bounds();
		if (!EntryWindow.Shards.Contains(InShard) || PreviousBounds.Intersects(Bounds)) return false;
		// 只保留上个服务窗口的边界。已交接的窗口前缘在余下分片送达之前继续使用原有前探优先级。
		const FVector Shift = (FVector(EntryWindow.Bounds.Min) - FVector(PreviousBounds.Min)) +
			(FVector(EntryWindow.Bounds.Max) - FVector(PreviousBounds.Max));
		FVector Direction = InSource.VelocityCellsPerSecond;
		if (Shift.Z == 0.0) Direction.Z = 0.0;
		if (FVector::DotProduct(Direction, Shift) <= 0.0) Direction = Shift;
		const FVector Travel = Direction.GetSafeNormal() * (FVector(EntryWindow.Bounds.Max) - FVector(EntryWindow.Bounds.Min)).Size();
		const FVector Start(InSource.Center);
		const FBox SweptGuard = FBox(FVector(Bounds.Min), FVector(Bounds.Max)).ExpandBy(InSource.View.CollisionGuardRadiusCells);
		return FMath::LineBoxIntersection(SweptGuard, Start, Start + Travel, Travel);
	}

	int32 CeilDividePositive(
		const int32 InValue,
		const int32 InDivisor)
	{
		return FMath::Max(
			0,
			(InValue + InDivisor - 1) /
			InDivisor);
	}

	FIntVector InterestToSection(
		const FIntVector& InCell)
	{
		return FIntVector(
			VoxelGeneration::FloorDivide(
				InCell.X,
				InterestSectionSide),
			VoxelGeneration::FloorDivide(
				InCell.Y,
				InterestSectionSide),
			VoxelGeneration::FloorDivide(
				InCell.Z,
				InterestSectionSide));
	}

	bool IsInsideRadius(
		const FIntVector& InDeltaCells,
		const int32 InRadius)
	{
		if (InRadius < 0)
		{
			return false;
		}

		const int64 RadiusSquared =
			static_cast<int64>(InRadius) *
			InRadius;

		return
			static_cast<int64>(InDeltaCells.X) *
				InDeltaCells.X +
			static_cast<int64>(InDeltaCells.Y) *
				InDeltaCells.Y +
			static_cast<int64>(InDeltaCells.Z) *
				InDeltaCells.Z <=
			RadiusSquared;
	}
	bool SectionIntersectsRadius(
		const FIntVector& InSection,
		const FIntVector& InCenter,
		const int32 InRadius)
	{
		if (InRadius <= 0)
		{
			return false;
		}
		const FIntVector Min = InSection * InterestSectionSide;
		const FIntVector Max = Min + FIntVector(InterestSectionSide);
		const FIntVector Nearest(
			FMath::Clamp(InCenter.X, Min.X, Max.X),
			FMath::Clamp(InCenter.Y, Min.Y, Max.Y),
			FMath::Clamp(InCenter.Z, Min.Z, Max.Z));
		return IsInsideRadius(Nearest - InCenter, InRadius);
	}

	bool IsInsideFineVolume(
		const FIntVector& InDeltaCells,
		const int32 InHorizontalRadius,
		const int32 InVerticalRadius)
	{
		if (InHorizontalRadius < 0 ||
			InVerticalRadius < 0 ||
			FMath::Abs(InDeltaCells.Z) > InVerticalRadius)
		{
			return false;
		}

		const int64 RadiusSquared =
			static_cast<int64>(InHorizontalRadius) *
			InHorizontalRadius;

		return
			static_cast<int64>(InDeltaCells.X) *
				InDeltaCells.X +
			static_cast<int64>(InDeltaCells.Y) *
				InDeltaCells.Y <=
			RadiusSquared;
	}


}

bool FVoxelInterestManager::InitializeFineResidency(FVoxelFineResidency& InOutResidency,
	const FVoxelStreamingSource& InSource, const FVoxelWorldManifest& InManifest,
	const FVoxelViewSettings& InSettings, FString& OutError) const
{
	const FVoxelFineWindowSettings Window = InSettings.Fine.WindowSettings(InSource.View);
	return InOutResidency.Initialize(InSource.Id, Window, InSource.Center,
		InSource.View.CollisionGuardRadiusCells,
		InManifest.Settings.MinZ, InManifest.Settings.MaxZ, OutError);
}

FVoxelInterestSet FVoxelInterestManager::Compute(
	TConstArrayView<FVoxelStreamingSource> InSources,
	const FVoxelWorldManifest& InManifest,
	const FVoxelViewSettings& InViewSettings,
	const FVoxelInterestSet* InPrevious) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewInterestPlan);

	FVoxelInterestSet Prepared;
	if (!VoxelViewLod::ValidateTopology(InViewSettings.Lod, Prepared.PlanningError)) return Prepared;
	FVoxelFinePageLayout Layout;
	FVoxelFineResidencyLeases Leases;
	if (!InViewSettings.Fine.Validate(InViewSettings.DefaultSourceView, Prepared.PlanningError) ||
		!Layout.Initialize(InViewSettings.Fine.MaximumPageLevel, InViewSettings.Fine.ShardSideCells,
			InViewSettings.Fine.FirstMergeDistanceCells, Prepared.PlanningError))
	{
		return Prepared;
	}

	for (const FVoxelStreamingSource& Source :
		InSources)
	{
		FVoxelFineResidency Residency;
		const FVoxelFineResidency* Fine = nullptr;
		if (Source.Has(EVoxelStreamingCapability::FineVisual))
		{
			FVoxelFineMovementDelta Movement;
			if (!InViewSettings.Fine.Validate(Source.View, Prepared.PlanningError) ||
				!InitializeFineResidency(Residency, Source, InManifest, InViewSettings, Prepared.PlanningError) ||
				!Residency.UpdateMovement(Source.Center, Source.VelocityCellsPerSecond, Source.View.FinePredictionSeconds,
					Movement, Prepared.PlanningError) ||
				!BuildFineShardDemand(Source, Residency, Prepared, Prepared.PlanningError) ||
				!Layout.SetSource(Source.Id, Source.Center, Prepared.PlanningError) ||
				!Layout.ApplyResidencyDelta(Leases.SetSource(Source.Id, Residency.ResidentShards()), Prepared.PlanningError))
			{
				return Prepared;
			}
			Fine = &Residency;
		}
		AddExactSource(
			Source,
			InManifest,
			InViewSettings,
			Prepared,
			InPrevious, Fine);
		if (!Prepared.PlanningError.IsEmpty())
		{
			return Prepared;
		}

	}
	while (Layout.IsPending())
	{
		FVoxelFinePageLayoutDelta Delta;
		Layout.Advance(64, Delta);
	}
	Prepared.FineShardPages = Layout.GetPages();
	for (const auto& Pair : Prepared.FineShardPages)
	{
		for (const FVoxelFineShardKey& Shard : Pair.Value.Shards)
		{
			Prepared.FineShardOwners.Add(Shard, Pair.Key);
		}
	}
	return Finalize(InSources, InManifest, InViewSettings, MoveTemp(Prepared));
}

void FVoxelInterestManager::BuildSourceExact(const FVoxelStreamingSource& InSource,
	const FVoxelWorldManifest& InManifest, const FVoxelViewSettings& InSettings,
	FVoxelInterestSet& OutInterest, const FVoxelInterestSet* InPrevious, const FVoxelFineResidency* InFineResidency) const
{
	AddExactSource(InSource, InManifest, InSettings, OutInterest, InPrevious, InFineResidency);
}

FVoxelInterestSet FVoxelInterestManager::Finalize(TConstArrayView<FVoxelStreamingSource> InSources,
	const FVoxelWorldManifest& InManifest, const FVoxelViewSettings& InViewSettings,
FVoxelInterestSet Result, const FVoxelInterestSet* InPrevious, const bool bInRebuildCoarse, FVoxelTerrainDomainPlanner* InPersistentCoarse, const bool bAllowPendingCoarse) const
{
	if (!Result.PlanningError.IsEmpty() || InManifest.Settings.MinZ >= InManifest.Settings.MaxZ ||
		InManifest.Settings.MinZ % VoxelBlock::Size != 0 || InManifest.Settings.MaxZ % VoxelBlock::Size != 0)
	{
		if (Result.PlanningError.IsEmpty()) Result.PlanningError = TEXT("世界竖向边界必须与体素区段对齐");
		return Result;
	}
	int32 FineCount = 0;
	for (const auto& Pair : Result.Exact) FineCount += Pair.Value.bFineRender ? 1 : 0;
	const int64 PageCount64 = int64(FineCount) + Result.FineShardPages.Num();
	if (PageCount64 > MAX_int32)
	{ Result.PlanningError = TEXT("Oversized: Fine Page plan rows"); return Result; }
	const bool bReusePages = InPrevious && InPrevious->FinePagePlan && InPrevious->FineSections &&
		(!Resources || (InPrevious->CompositionLease && InPrevious->CompositionLease->IsOwnedBy(*Resources))) &&
		InPrevious->FineSections->Num() == FineCount && InPrevious->FineShardPages.Num() == Result.FineShardPages.Num() &&
		Algo::AllOf(Result.Exact, [InPrevious](const auto& Pair)
		{
			return !Pair.Value.bFineRender || InPrevious->FineSections->Contains(Pair.Key);
		}) &&
		Algo::AllOf(Result.FineShardPages, [InPrevious](const auto& Pair)
		{
			return InPrevious->FineShardPages.Contains(Pair.Key);
		});
	if (bReusePages)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_InterestReuseFinePagePlan);
		Result.FineSections = InPrevious->FineSections;
		Result.FinePagePlan = InPrevious->FinePagePlan;
	}
	else
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_InterestBuildFinePagePlan);
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> FinePlanLease;
		if (Resources)
		{
			const uint64 PlanBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFinePagePlan>() +
				VoxelBoundedAllocation::SetBytes<FVoxelFinePageKey>(int32(PageCount64)) +
				VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelFinePageKey>(FineCount) +
				VoxelBoundedAllocation::WorkerSharedBytes<TSet<FIntVector>>() + VoxelBoundedAllocation::SetBytes<FIntVector>(FineCount);
			const auto Limits = Resources->Snapshot().Limits;
			if (PlanBytes > Limits.InputBytes)
			{ Result.PlanningError = TEXT("Oversized: Fine Page plan capacity"); return Result; }
			if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input, PlanBytes, FinePlanLease))
			{ Result.PlanningError = TEXT("CapacityBlocked: Fine Page plan capacity"); return Result; }
		}
		const auto Sections = FinePlanLease ? VoxelBoundedAllocation::MakeWorkerShared<TSet<FIntVector>>(FinePlanLease) :
			MakeShared<TSet<FIntVector>, ESPMode::ThreadSafe>();
		const auto Pages = FinePlanLease ? VoxelBoundedAllocation::MakeWorkerShared<FVoxelFinePagePlan>(FinePlanLease) :
			MakeShared<FVoxelFinePagePlan, ESPMode::ThreadSafe>();
		Sections->Reserve(FineCount);
		Pages->Pages.Reserve(int32(PageCount64));
		Pages->SectionOwners.Reserve(FineCount);
		for (const auto& Pair : Result.Exact)
		{
			if (!Pair.Value.bFineRender) continue;
			Sections->Add(Pair.Key);
			const FVoxelFinePageKey Page = FVoxelFinePageKey::FromSection(Pair.Key);
			Pages->Pages.Add(Page);
			Pages->SectionOwners.Add(Pair.Key, Page);
		}
		for (const auto& Pair : Result.FineShardPages) Pages->Pages.Add(Pair.Key);
		Result.FineSections = Sections;
		Result.FinePagePlan = Pages;
	}
	const auto& FinePages = Result.FinePagePlan;
	bool bRetainCoarse = !bInRebuildCoarse && InPrevious;
	if (!bRetainCoarse && !FVoxelTerrainDomainPlanner::Build(InSources, InManifest, InViewSettings, Result, Result.PlanningError, InPersistentCoarse))
	{
		if (!bAllowPendingCoarse || !InPrevious || !Result.PlanningError.StartsWith(TEXT("PlanningPending"))) return Result;
		// 移动窗口先提交最新近景和碰撞，粗域游标继续推进，沿用上一版粗域直到可整体交接。
		Result.PlanningError.Reset();
		bRetainCoarse = true;
	}
	if (bRetainCoarse)
	{
		const int64 GeometryRows64 = int64(InPrevious->Geometry.Num()) + FinePages->Pages.Num();
		if (GeometryRows64 > MAX_int32)
		{ Result.PlanningError = TEXT("Oversized: retained coarse geometry rows"); return Result; }
		if (Resources)
		{
			const uint64 Bytes = VoxelBoundedAllocation::SetBytes<FVoxelSurfaceTileKey>(InPrevious->Surface.Num()) +
				VoxelBoundedAllocation::SetBytes<FVoxelMacroTileKey>(InPrevious->Macro.Num()) +
				VoxelBoundedAllocation::SetBytes<FVoxelTerrainSpatialKey>(InPrevious->ResolutionFloorPages.Num()) +
				VoxelBoundedAllocation::MapBytes<FVoxelTerrainSpatialKey, FVoxelTerrainGeometry>(int32(GeometryRows64));
			if (Bytes > Resources->Snapshot().Limits.InputBytes)
			{ Result.PlanningError = TEXT("Oversized: retained coarse geometry capacity"); return Result; }
			if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
				FMath::Max<uint64>(1, Bytes), Result.CoarseCompositionLease))
			{ Result.PlanningError = TEXT("CapacityBlocked: retained coarse geometry capacity"); return Result; }
		}
		Result.CoarseFailedRootCount = InPrevious->CoarseFailedRootCount;
		Result.Surface = InPrevious->Surface;
		Result.Macro = InPrevious->Macro;
		Result.ResolutionFloorPages = InPrevious->ResolutionFloorPages;
		Result.Geometry.Reserve(int32(GeometryRows64));
		for (const auto& Pair : InPrevious->Geometry)
		{
			if (Pair.Key.Representation != EVoxelTerrainRepresentation::Fine) Result.Geometry.Add(Pair.Key, Pair.Value);
		}
		for (const FVoxelFinePageKey& Page : FinePages->Pages)
		{
			const FVoxelTerrainSpatialKey Key{EVoxelTerrainRepresentation::Fine, Page.Coordinate, Page.Level};
			Result.Geometry.Add(Key, {Key, 1, InManifest.Settings.MinZ, InManifest.Settings.MaxZ, InManifest.BaseSampleHash, InManifest.RegistryHash});
		}
		for (auto& Pair : Result.Sources)
		{
			if (const auto* Old = InPrevious->Sources.Find(Pair.Key))
			{
				// Keep the footprint and the pages from the same accepted coarse plan during the fine-first handoff.
				for (int32 Stage = 0; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
				{
					Pair.Value.FirstSideCells[Stage] = Old->FirstSideCells[Stage];
					Pair.Value.StageCenters[Stage] = Old->bHasStageCenters ? Old->StageCenters[Stage] : Old->Source.GetLayoutCenter();
				}
				Pair.Value.bHasStageCenters = true;
			}
		}
	}
	if (!ReserveFinalization(Result, FineCount, Result.PlanningError)) return Result;
	// 排序随不可变范围快照在后台完成，主线程只消费索引，不重新分配、排序数万个节点。
	auto Distance = [&InSources](const FBox& Bounds, const bool bColumn, const bool bFullOnly, const int32 InPriority)
	{
		double Best = MAX_dbl;
		for (const FVoxelStreamingSource& Source : InSources)
		{
			if (!Source.Has(EVoxelStreamingCapability::FineVisual) || Source.GetSchedulingPriority() != InPriority ||
				(bFullOnly && !Source.Has(EVoxelStreamingCapability::WorldVisual))) continue;
			FVector Position(Source.Center);
			if (bColumn) Position.Z = 0.0;
			Best = FMath::Min(Best, FMath::Sqrt(Bounds.ComputeSquaredDistanceToPoint(Position)));
		}
		return Best;
	};
	auto ViewPriority = [&InSources](const FBox& Bounds, const bool bColumn,
		const int32 FVoxelStreamingSourceView::* RadiusField, const int32 WorldRadius = 0)
	{
		int32 Priority = MAX_int32;
		int32 NearestPriority = MAX_int32;
		double NearestDistanceSquared = MAX_dbl;
		for (const FVoxelStreamingSource& Source : InSources)
		{
			if (!Source.Has(EVoxelStreamingCapability::FineVisual) ||
				(!RadiusField && !Source.Has(EVoxelStreamingCapability::WorldVisual)))
			{
				continue;
			}
			FVector Position(Source.Center);
			if (bColumn) Position.Z = 0.0;
			const double DistanceSquared = Bounds.ComputeSquaredDistanceToPoint(Position);
			if (DistanceSquared < NearestDistanceSquared)
			{
				NearestDistanceSquared = DistanceSquared;
				NearestPriority = Source.GetSchedulingPriority();
			}
			if (!Source.Has(EVoxelStreamingCapability::WorldVisual) &&
				!Source.Has(EVoxelStreamingCapability::LocalRefinement)) continue;
			const int32 Radius = RadiusField ? Source.View.*RadiusField : WorldRadius;
			if (Radius > 0 && DistanceSquared <= FMath::Square(static_cast<double>(Radius)))
			{
				Priority = FMath::Min(Priority, Source.GetSchedulingPriority());
			}
		}
		return Priority != MAX_int32 ? Priority : NearestPriority;
	};
	for (const auto& Pair : Result.Exact)
	{
		if (!Pair.Value.bFineRender) continue;
		FVoxelViewAdmission& A = Result.Admissions.AddDefaulted_GetRef();
		A.Kind = EVoxelViewAdmissionKind::Fine;
		A.FineKey = Pair.Key;
		const FVector Center(Pair.Key * InterestSectionSide + FIntVector(InterestSectionSide / 2));
		A.Priority = Pair.Value.Priority;
		A.DistanceCells = Distance(FBox(Center, Center), false, false, A.Priority);
	}
	for (const FVoxelSurfaceTileKey& Key : Result.Surface)
	{
		FVoxelViewAdmission& A = Result.Admissions.AddDefaulted_GetRef();
		A.Kind = EVoxelViewAdmissionKind::Surface;
		A.SurfaceKey = Key;
		const int32 Side = 16 << Key.Level;
		const FVector Center((Key.Coordinate.X + 0.5) * Side, (Key.Coordinate.Y + 0.5) * Side, 0.0);
		const FVector Min(Key.Coordinate.X * Side, Key.Coordinate.Y * Side, 0.0);
		A.Priority = ViewPriority(FBox(Min, Min + FVector(Side, Side, 0.0)), true,
			&FVoxelStreamingSourceView::SurfaceRadiusCells);
		A.DistanceCells = Distance(FBox(Min, Min + FVector(Side, Side, 0.0)), true, false, A.Priority);
		Result.SurfacePriorities.Add(Key, A.Priority);
	}
	for (const FVoxelMacroTileKey& Key : Result.Macro)
	{
		FVoxelViewAdmission& A = Result.Admissions.AddDefaulted_GetRef();
		A.Kind = EVoxelViewAdmissionKind::Macro;
		A.MacroKey = Key;
		const int32 Side = 16 << Key.Level;
		const FVector Center((Key.Coordinate.X + 0.5) * Side, (Key.Coordinate.Y + 0.5) * Side, 0.0);
		const FVector Min(Key.Coordinate.X * Side, Key.Coordinate.Y * Side, 0.0);
		A.Priority = ViewPriority(FBox(Min, Min + FVector(Side, Side, 0.0)), true,
			&FVoxelStreamingSourceView::MacroRadiusCells);
		A.DistanceCells = Distance(FBox(Min, Min + FVector(Side, Side, 0.0)), true, false, A.Priority);
		Result.MacroPriorities.Add(Key, A.Priority);
	}
	FVoxelCoverageIndex DependencyIndex;
	if (Resources) DependencyIndex.BindResources(Resources.ToSharedRef(), Consumer);
	for (const auto& Pair : Result.Geometry)
	{
		FVoxelCoverageRecord Record;
		Record.Geometry = Pair.Value;
		if (!Pair.Key.TryBounds(Pair.Value.WorldMinZ, Pair.Value.WorldMaxZ, Record.Min, Record.Max) ||
			!DependencyIndex.Upsert(Record, Result.PlanningError)) return Result;
	}
	for (const auto& Pair : Result.Exact)
	{
		const auto& Demand = Pair.Value;
		const bool bCritical =
			Demand.bWarmupData || Demand.bWarmupCollision || Demand.bMovementCriticalData || Demand.bMovementCriticalCollision || Demand.bMovementCriticalFine;
		if (const auto* Page = Result.FinePagePlan->SectionOwners.Find(Pair.Key))
		{
			int32* Priority = Result.FinePagePriorities.Find(*Page);
			if (Priority)
			{
				*Priority = FMath::Min(*Priority, Demand.Priority);
			}
			else
			{
				Result.FinePagePriorities.Add(*Page, Demand.Priority);
			}
			if (bCritical)
			{
				Result.CriticalFinePages.Add(*Page);
			}
		}
		if (!bCritical)
		{
			continue;
		}
		DependencyIndex.AnyRecord(Pair.Key * InterestSectionSide - FIntVector(1), (Pair.Key + FIntVector(1)) * InterestSectionSide + FIntVector(1),
			[&Result](const FVoxelCoverageRecord& Record)
			{
				Result.CriticalDependencies.Add(Record.Geometry.Key);
				return false;
			});
	}
	Result.Admissions.Sort();
	for (const auto& Admission : Result.Admissions)
		if (Result.AdmissionPriorities.IsEmpty() || Result.AdmissionPriorities.Last() != Admission.Priority)
			Result.AdmissionPriorities.Add(Admission.Priority);
	for (int32 Index = 0; Index < Result.Admissions.Num(); ++Index)
	{
		Result.AdmissionLanes[static_cast<uint8>(Result.Admissions[Index].Kind)].Add(Index);
	}

	if (!RefreshPriorities(InSources, InViewSettings.DefaultSourceView.FineLevel0RadiusCells, Result, Result.PlanningError, Resources, Consumer))
	{
		return Result;
	}
	BuildPublicationInputs(Result, Result.PlanningError);
	return Result;
}

bool FVoxelInterestManager::RefreshPriorities(TConstArrayView<FVoxelStreamingSource> InSources,
	const int32 InP0RadiusCells, FVoxelInterestSet& InOutInterest, FString& OutError,
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources, const FVoxelGenerationConsumerKey& InConsumer)
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> SourceLease;
	if (InResources)
	{
		const uint64 Bytes = 2 * VoxelBoundedAllocation::ArrayBytes<FVoxelStreamingSource>(InSources.Num());
		if (Bytes > InResources->Snapshot().Limits.WorkingBytes)
		{ OutError = TEXT("Oversized: priority Source arrays"); return false; }
		if (!InResources->Acquire(InConsumer, EVoxelTerrainResourcePool::Working, FMath::Max<uint64>(1, Bytes), SourceLease))
		{ OutError = TEXT("CapacityBlocked: priority Source arrays"); return false; }
	}
	TArray<FVoxelStreamingSource> DataSources;
	TArray<FVoxelStreamingSource> VisualSources;
	DataSources.Reserve(InSources.Num()); VisualSources.Reserve(InSources.Num());
	for (const FVoxelStreamingSource& Source : InSources)
	{
		if (Source.Has(EVoxelStreamingCapability::Data))
		{
			DataSources.Add(Source);
		}
		if (Source.Has(EVoxelStreamingCapability::FineVisual))
		{
			VisualSources.Add(Source);
		}
	}
	const auto IsCritical = [](const FVoxelExactDemand& Demand)
	{
		return Demand.bWarmupData || Demand.bWarmupCollision || Demand.bMovementCriticalData ||
			Demand.bMovementCriticalFine || Demand.bMovementCriticalCollision;
	};
	const auto RefreshDemand = [&DataSources, &InOutInterest, &OutError, InP0RadiusCells](const FIntVector& Section, FVoxelExactDemand& Demand)
	{
		FVoxelTerrainGeometry Geometry;
		Geometry.Key = FVoxelTerrainSpatialKey::FineSection(Section);
		FVoxelTerrainGeometry GroupGeometry;
		GroupGeometry.Key = {EVoxelTerrainRepresentation::Fine, VoxelCollisionGroup::Coordinate(Section), 1};
		constexpr int32 GroupSide = VoxelCollisionGroup::SideCells;
		const FIntVector GroupAnchor = VoxelCollisionGroup::Anchor(Section);
		const bool bHasGroup = Demand.bCollision && InOutInterest.FineShardDemands.Contains(
			{GroupAnchor * InterestSectionSide, GroupSide});
		bool bFound = false;
		for (const FVoxelStreamingSource& Source : DataSources)
		{
			const auto* Contribution = InOutInterest.Sources.Find(Source.Id);
			if (!Contribution) continue;
			const bool bDataContribution = Contribution->DataSections.Contains(Section);
			if (!bDataContribution && !Contribution->CollisionSections.Contains(Section)) continue;
			FVoxelTerrainTaskRole Role;
			Role.bInteractive = SectionIntersectsRadius(Section, Source.Center, Source.ExactRadius);
			if (Contribution->FineResidency)
			{
				Role.bCollisionGuard = Contribution->SimulationSections.Contains(Section);
				if (!Role.bCollisionGuard && Source.Has(EVoxelStreamingCapability::Collision))
				{
					const auto& Guard = Contribution->FineResidency->GetGuard();
					Role.bCollisionGuard = Guard.Contains(Section) || Contribution->FineResidency->IsMovementCorridorSection(Section);
					if (bHasGroup && Demand.bMovementCriticalCollision)
					{
						// 碰撞由锚点提交，组内其余分片也必须及时提供精确数据。
						for (int32 Member = 0; Member < VoxelCollisionGroup::MemberCount && !Role.bCollisionGuard; ++Member)
						{
							const FIntVector MemberSection = VoxelCollisionGroup::Member(GroupAnchor, Member);
							Role.bCollisionGuard = Guard.Contains(MemberSection) || Contribution->FineResidency->IsMovementCorridorSection(MemberSection);
						}
					}
				}
			}
			else
			{
				Role.bCollisionGuard = Contribution->CollisionSections.Contains(Section);
			}
			if (Demand.bCollision && Contribution->FineResidency && Source.Has(EVoxelStreamingCapability::Collision))
			{
				const FIntVector Min = Section * InterestSectionSide;
				for (int32 Side = InterestSectionSide; Side <= 64 && !Role.bAheadPrefetch; Side *= 2)
				{
					FIntVector ShardMin;
					if (FVoxelFineSpatial::TrySnap(Min, Side, ShardMin))
						Role.bAheadPrefetch = IsFineEntryAhead(Source, *Contribution->FineResidency, {ShardMin, Side});
				}
			}
			FVoxelTerrainServicePriority Candidate;
			const bool bBackgroundCollision = !bDataContribution && !Role.bInteractive && !Role.bCollisionGuard && !Role.bAheadPrefetch;
			const bool bUseGroupPriority = bHasGroup && (Role.bCollisionGuard || bBackgroundCollision);
			if (!FVoxelTerrainPriority::Resolve(bUseGroupPriority ? GroupGeometry : Geometry,
				Role, MakeArrayView(&Source, 1), Source.View.FineLevel0RadiusCells, Candidate, OutError)) return false;
			// 全窗口碰撞只补后台覆盖；近身数据、模拟和其他 Source 仍按各自真实需求提升优先级。
			if (bBackgroundCollision)
				Candidate.Band = EVoxelTerrainServiceBand::P6;
			if (!bFound || FVoxelTerrainWorkSelection::HigherPriority(Candidate, Demand.ServicePriority))
			{
				Demand.ServicePriority = Candidate;
				bFound = true;
			}
		}
		if (!bFound) { OutError = TEXT("Runtime需求缺少仍有效的Source贡献"); return false; }
		Demand.Priority = Demand.ServicePriority.SourcePriority;
		Demand.DistanceCells = Demand.ServicePriority.DistanceCells;
		Demand.ForwardScore = Demand.ServicePriority.ForwardScore;
		const FVoxelStreamingSource* Winner = DataSources.FindByPredicate([&Demand](const FVoxelStreamingSource& Source)
		{
			return Source.Id == Demand.ServicePriority.SourceStableKey;
		});
		check(Winner);
		const FIntVector Min = Section * InterestSectionSide;
		const FIntVector Max = Min + FIntVector(InterestSectionSide);
		const FVector2D Delta(FMath::Clamp(Winner->Center.X, Min.X, Max.X) - Winner->Center.X,
			FMath::Clamp(Winner->Center.Y, Min.Y, Max.Y) - Winner->Center.Y);
		Demand.HorizontalDistanceCells = Delta.Size();
		return true;
	};
	for (auto& Pair : InOutInterest.Exact)
	{
		if (!RefreshDemand(Pair.Key, Pair.Value))
		{
			return false;
		}
	}
	for (auto& Pair : InOutInterest.Warmup)
	{
		if (!RefreshDemand(Pair.Key, Pair.Value))
		{
			return false;
		}
	}
	InOutInterest.FinePageServicePriorities.Reset();
	InOutInterest.GeometryServicePriorities.Reset();
	InOutInterest.FinePagePriorities.Reset();
	InOutInterest.SurfacePriorities.Reset();
	InOutInterest.MacroPriorities.Reset();
	InOutInterest.CriticalFinePages.Reset();
	const int32 PageCount = InOutInterest.FinePagePlan ? InOutInterest.FinePagePlan->Pages.Num() : 0;
	// Reset 后必须重新固定哈希容量，不能依赖复制容器恰好保留旧 slack。
	InOutInterest.FinePageServicePriorities.Reserve(PageCount);
	InOutInterest.FinePagePriorities.Reserve(PageCount);
	InOutInterest.CriticalFinePages.Reserve(PageCount);
	InOutInterest.GeometryServicePriorities.Reserve(InOutInterest.Geometry.Num());
	InOutInterest.SurfacePriorities.Reserve(InOutInterest.Surface.Num());
	InOutInterest.MacroPriorities.Reserve(InOutInterest.Macro.Num());
	for (auto& Pair : InOutInterest.FineShardDemands)
	{
		const FVoxelFineShardKey& Shard = Pair.Key;
		if (Pair.Value.bCollisionOnly)
		{
			Pair.Value.ServicePriority = InOutInterest.Exact.FindChecked(Shard.Min / InterestSectionSide).ServicePriority;
			continue;
		}
		FVoxelTerrainGeometry Geometry;
		Geometry.Key = {EVoxelTerrainRepresentation::Fine, Shard.Min / Shard.SideCells,
			uint8(FMath::FloorLog2(uint32(Shard.SideCells / 16)))};
		bool bFound = false;
		Pair.Value.bCriticalDependency = false;
		const FIntVector First = Shard.Min / InterestSectionSide;
		const int32 Side = Shard.SideCells / InterestSectionSide;
		for (const FVoxelStreamingSource& Source : VisualSources)
		{
			const auto* Contribution = InOutInterest.Sources.Find(Source.Id);
			if (!Contribution || !Contribution->GetFineShards().Contains(Shard)) continue;
			FVoxelTerrainTaskRole Role;
			const TSet<FIntVector>& Guard = Contribution->FineResidency && Source.Has(EVoxelStreamingCapability::Collision)
				? Contribution->FineResidency->GetGuard() : Contribution->CollisionSections;
			for (int32 Index = 0; Index < Side * Side * Side && !Role.bCollisionGuard; ++Index)
			{
				const FIntVector Section = First + FIntVector(Index % Side, (Index / Side) % Side, Index / (Side * Side));
				Role.bCollisionGuard = Guard.Contains(Section) ||
					(Contribution->FineResidency && (Contribution->SimulationSections.Contains(Section) ||
						Contribution->FineResidency->IsMovementCorridorSection(Section)));
			}
			Role.bAheadPrefetch = Contribution->FineResidency &&
				Source.Has(EVoxelStreamingCapability::Collision) && IsFineEntryAhead(Source, *Contribution->FineResidency, Shard);
			Pair.Value.bCriticalDependency |= Role.bCollisionGuard || Role.bAheadPrefetch;
			FVoxelTerrainServicePriority Candidate;
			if (!FVoxelTerrainPriority::Resolve(Geometry, Role, MakeArrayView(&Source, 1), Source.View.FineLevel0RadiusCells, Candidate, OutError)) return false;
			if (!bFound || FVoxelTerrainWorkSelection::HigherPriority(Candidate, Pair.Value.ServicePriority))
			{
				Pair.Value.ServicePriority = Candidate;
				bFound = true;
			}
		}
		if (!bFound) { OutError = TEXT("Fine Shard需求缺少空间租约Source"); return false; }
	}
	if (InOutInterest.FinePagePlan)
	{
		for (const FVoxelFinePageKey& Page : InOutInterest.FinePagePlan->Pages)
		{
			FVoxelTerrainServicePriority Priority;
			bool bFound = false;
			if (Page.Level == 0)
			{
				if (const auto* Demand = InOutInterest.Exact.Find(Page.Coordinate))
				{
					Priority = Demand->ServicePriority;
					bFound = true;
					if (IsCritical(*Demand)) InOutInterest.CriticalFinePages.Add(Page);
				}
			}
			else if (const auto* Layout = InOutInterest.FineShardPages.Find(Page))
			{
				for (const FVoxelFineShardKey& Shard : Layout->Shards)
				{
					const auto& Demand = InOutInterest.FineShardDemands.FindChecked(Shard);
					if (!bFound || FVoxelTerrainWorkSelection::HigherPriority(Demand.ServicePriority, Priority))
					{
						Priority = Demand.ServicePriority;
						bFound = true;
					}
					if (Demand.bCriticalDependency) InOutInterest.CriticalFinePages.Add(Page);
				}
			}
			if (!bFound) { OutError = TEXT("Fine Page缺少F0或Shard布局所有权"); return false; }
			InOutInterest.FinePageServicePriorities.Add(Page, Priority);
			InOutInterest.FinePagePriorities.Add(Page, Priority.SourcePriority);
		}
	}
	for (const auto& Pair : InOutInterest.Geometry)
	{
		if (Pair.Key.Representation == EVoxelTerrainRepresentation::Fine)
		{
			const auto* Priority = InOutInterest.FinePageServicePriorities.Find({Pair.Key.Coordinate, Pair.Key.Level});
			if (!Priority) { OutError = TEXT("Fine Geometry缺少已接受Page布局"); return false; }
			InOutInterest.GeometryServicePriorities.Add(Pair.Key, *Priority);
			continue;
		}
		FVoxelTerrainTaskRole Role;
		Role.bCollisionGuard = InOutInterest.CriticalDependencies.Contains(Pair.Key);
		FVoxelTerrainServicePriority Priority;
		if (!FVoxelTerrainPriority::Resolve(Pair.Value, Role, VisualSources, InP0RadiusCells, Priority, OutError))
		{
			return false;
		}
		InOutInterest.GeometryServicePriorities.Add(Pair.Key, Priority);
		switch (Pair.Key.Representation)
		{
		case EVoxelTerrainRepresentation::Surface:
			InOutInterest.SurfacePriorities.Add({FIntPoint(Pair.Key.Coordinate.X, Pair.Key.Coordinate.Y), Pair.Key.Level}, Priority.SourcePriority);
			break;
		case EVoxelTerrainRepresentation::Macro:
			InOutInterest.MacroPriorities.Add({FIntPoint(Pair.Key.Coordinate.X, Pair.Key.Coordinate.Y), Pair.Key.Level}, Priority.SourcePriority);
			break;
		default:
			break;
		}
	}
	for (FVoxelViewAdmission& Admission : InOutInterest.Admissions)
	{
		const FVoxelTerrainServicePriority* Priority = nullptr;
		switch (Admission.Kind)
		{
		case EVoxelViewAdmissionKind::Fine:
			Priority = &InOutInterest.Exact.FindChecked(Admission.FineKey).ServicePriority;
			break;
		case EVoxelViewAdmissionKind::Surface:
			Priority = InOutInterest.GeometryServicePriorities.Find({EVoxelTerrainRepresentation::Surface,
				FIntVector(Admission.SurfaceKey.Coordinate.X, Admission.SurfaceKey.Coordinate.Y, 0), Admission.SurfaceKey.Level});
			break;
		case EVoxelViewAdmissionKind::Macro:
			Priority = InOutInterest.GeometryServicePriorities.Find({EVoxelTerrainRepresentation::Macro,
				FIntVector(Admission.MacroKey.Coordinate.X, Admission.MacroKey.Coordinate.Y, 0), Admission.MacroKey.Level});
			break;
		}
		if (!Priority)
		{
			OutError = TEXT("Admission缺少已接受的空间优先级");
			return false;
		}
		Admission.Priority = Priority->SourcePriority;
		Admission.DistanceCells = Priority->DistanceCells;
	}
	InOutInterest.Admissions.Sort();
	InOutInterest.AdmissionPriorities.Reset();
	InOutInterest.AdmissionPriorities.Reserve(InOutInterest.Admissions.Num());
	for (TArray<int32>& Lane : InOutInterest.AdmissionLanes)
	{
		Lane.Reset();
		Lane.Reserve(InOutInterest.Admissions.Num());
	}
	for (int32 Index = 0; Index < InOutInterest.Admissions.Num(); ++Index)
	{
		const FVoxelViewAdmission& Admission = InOutInterest.Admissions[Index];
		if (InOutInterest.AdmissionPriorities.IsEmpty() || InOutInterest.AdmissionPriorities.Last() != Admission.Priority)
		{
			InOutInterest.AdmissionPriorities.Add(Admission.Priority);
		}
		InOutInterest.AdmissionLanes[static_cast<uint8>(Admission.Kind)].Add(Index);
	}
	SortExactDemands(InOutInterest);
	OutError.Reset();
	return SettleFinalization(InOutInterest, OutError);
}

void FVoxelInterestManager::SortExactDemands(FVoxelInterestSet& Result)
{
	const auto IsCritical = [](const FVoxelExactDemand& Demand)
	{
		return Demand.bWarmupData || Demand.bWarmupCollision || Demand.bMovementCriticalData || Demand.bMovementCriticalFine ||
			   Demand.bMovementCriticalCollision;
	};

	Result.Exact.GetKeys(Result.ExactOrder);
	Result.ExactOrder.Sort(
		[&Result](const FIntVector& Left, const FIntVector& Right)
		{
			const FVoxelExactDemand& A = Result.Exact.FindChecked(Left);
			const FVoxelExactDemand& B = Result.Exact.FindChecked(Right);

			if (A.ServicePriority != B.ServicePriority)
			{
				return FVoxelTerrainWorkSelection::HigherPriority(A.ServicePriority, B.ServicePriority);
			}
			if (A.ServicePriority.Band == EVoxelTerrainServiceBand::P6)
			{
				const FIntVector LeftGroup = VoxelCollisionGroup::Coordinate(Left);
				const FIntVector RightGroup = VoxelCollisionGroup::Coordinate(Right);
				if (LeftGroup.X != RightGroup.X) return LeftGroup.X < RightGroup.X;
				if (LeftGroup.Y != RightGroup.Y) return LeftGroup.Y < RightGroup.Y;
				if (LeftGroup.Z != RightGroup.Z) return LeftGroup.Z < RightGroup.Z;
			}
			if (Left.X != Right.X)
			{
				return Left.X < Right.X;
			}
			if (Left.Y != Right.Y)
			{
				return Left.Y < Right.Y;
			}
			return Left.Z < Right.Z;
		});

	for (TArray<int32>& Lane : Result.ExactAdmissionLanes)
	{
		Lane.Reset();
	}

	for (int32 Index = 0; Index < Result.ExactOrder.Num(); ++Index)
	{
		const FVoxelExactDemand& Demand = Result.Exact.FindChecked(Result.ExactOrder[Index]);
		Result.ExactAdmissionLanes[IsCritical(Demand) ? 0 : 1].Add(Index);
	}
}

bool FVoxelInterestManager::ReserveDemands(FVoxelInterestSet& InOutInterest, FVoxelSourceInterest& InOutSource,
	const int32 InAdditionalKeys, FString& OutError) const
{
	if (!Resources) return true;
	const int64 DemandCount64 = int64(InOutInterest.Exact.Num()) + InAdditionalKeys;
	const int64 SourceCount64 = int64(InOutSource.DataSections.Num()) + InAdditionalKeys;
	if (InAdditionalKeys < 0 || DemandCount64 > MAX_int32 || SourceCount64 > MAX_int32)
	{ OutError = TEXT("Oversized: exact demand rows"); return false; }
	const int32 DemandCount = int32(DemandCount64), SourceCount = int32(SourceCount64);
	const uint64 OldBytes = InOutInterest.GetAllocatedBytes();
	using VoxelGenerationAllocation::AllocatedBytes;
	const uint64 OldTables = AllocatedBytes(InOutInterest.Exact) + AllocatedBytes(InOutInterest.Warmup);
	const uint64 OldSource = AllocatedBytes(InOutSource.DataSections) + AllocatedBytes(InOutSource.CollisionSections) + AllocatedBytes(InOutSource.SimulationSections);
	const uint64 NewTables = FMath::Max<uint64>(AllocatedBytes(InOutInterest.Exact), VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelExactDemand>(DemandCount)) +
		FMath::Max<uint64>(AllocatedBytes(InOutInterest.Warmup), VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelExactDemand>(DemandCount));
	const uint64 PerSet = VoxelBoundedAllocation::SetBytes<FIntVector>(SourceCount);
	const uint64 NewSource = FMath::Max<uint64>(PerSet, AllocatedBytes(InOutSource.DataSections)) +
		FMath::Max<uint64>(PerSet, AllocatedBytes(InOutSource.CollisionSections)) + FMath::Max<uint64>(PerSet, AllocatedBytes(InOutSource.SimulationSections));
	const uint64 NewBytes = OldBytes - OldTables - OldSource + NewTables + NewSource;
	const uint64 Peak = OldBytes + NewBytes;
	if (Peak > Resources->Snapshot().Limits.InputBytes)
	{ OutError = TEXT("Oversized: exact demand allocation peak"); return false; }
	if ((!InOutInterest.DemandLease && !Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
		FMath::Max<uint64>(1, Peak), InOutInterest.DemandLease)) || !InOutInterest.DemandLease->Resize(FMath::Max<uint64>(1, Peak)))
	{ OutError = TEXT("CapacityBlocked: exact demand allocation peak"); return false; }
	InOutInterest.Exact.Reserve(DemandCount); InOutInterest.Warmup.Reserve(DemandCount);
	InOutSource.DataSections.Reserve(SourceCount);
	InOutSource.CollisionSections.Reserve(SourceCount);
	InOutSource.SimulationSections.Reserve(SourceCount);
	check(InOutInterest.GetAllocatedBytes() <= NewBytes);
	const bool bResized = InOutInterest.DemandLease->Resize(FMath::Max<uint64>(1, NewBytes));
	check(bResized);
	OutError.Reset(); return true;
}

void FVoxelInterestManager::AddExactSource(
	const FVoxelStreamingSource& InSource,
	const FVoxelWorldManifest& InManifest,
	const FVoxelViewSettings& InViewSettings,
	FVoxelInterestSet& InOutInterest,
	const FVoxelInterestSet* InPrevious, const FVoxelFineResidency* InFineResidency) const
{
	if (Resources)
	{
		const uint64 Bytes = InOutInterest.GetAllocatedBytes() +
			VoxelBoundedAllocation::MapBytes<FGuid, FVoxelSourceInterest>(InOutInterest.Sources.Num() + 1);
		if ((!InOutInterest.DemandLease && !Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
			Bytes, InOutInterest.DemandLease)) || (InOutInterest.DemandLease && !InOutInterest.DemandLease->Resize(Bytes)))
		{ InOutInterest.PlanningError = TEXT("CapacityBlocked: exact Source table"); return; }
		InOutInterest.Sources.Reserve(InOutInterest.Sources.Num() + 1);
	}
	FVoxelSourceInterest& SourceInterest = InOutInterest.Sources.FindOrAdd(InSource.Id);
	SourceInterest.Source = InSource;
	if (!InSource.Has(EVoxelStreamingCapability::Data))
	{
		return;
	}
	FString Error;
	TSet<FIntVector> Guard;
	TSet<FIntVector> ExplicitData;
	FVoxelFineSpatialCapacity ExplicitCapacity{Resources, Consumer, EVoxelTerrainResourcePool::Working};
	FVoxelFineSpatialCapacity GuardCapacity = ExplicitCapacity;
	const bool bFine = InSource.Has(EVoxelStreamingCapability::FineVisual);
	const bool bUseFixedFineGroups = InViewSettings.Fine.MaximumPageLevel == 1;
	if (bFine)
	{
		if (!InFineResidency)
		{
			InOutInterest.PlanningError = TEXT("Fine需求缺少InterestRuntime持有的驻留窗口");
			return;
		}
	}
	else if (InSource.Has(EVoxelStreamingCapability::Collision) && InSource.CollisionRadius > 0)
	{
		const int64 GuardRadius = int64(InSource.CollisionRadius) + CustomModelPaddingCells;
		if (GuardRadius > MAX_int32)
		{
			InOutInterest.PlanningError = TEXT("Oversized: custom model collision demand");
			return;
		}
		const FVector Start(InSource.Center);
		const FVector End = Start + InSource.VelocityCellsPerSecond * InSource.View.FinePredictionSeconds;
		if (!FVoxelFineSpatial::GatherSweptGuard(Start, End, int32(GuardRadius),
			InManifest.Settings.MinZ, InManifest.Settings.MaxZ, 262144, Guard, Error, &GuardCapacity))
		{
			InOutInterest.PlanningError = MoveTemp(Error);
			return;
		}
	}
	const bool bUsesInteractionData = !bFine || !InSource.bLocalView;
	if (bUsesInteractionData && InSource.ExactRadius >= 0 && !FVoxelFineSpatial::GatherDataCylinder(InSource.Center,
		InSource.ExactRadius, FMath::Max(1, InSource.ExactRadius),
		InManifest.Settings.MinZ, InManifest.Settings.MaxZ, ExplicitData, Error, &ExplicitCapacity))
	{
		InOutInterest.PlanningError = MoveTemp(Error);
		return;
	}
	const TSet<FIntVector>& GuardKeys = bFine && InSource.Has(EVoxelStreamingCapability::Collision) ? InFineResidency->GetGuard() : Guard;
	const int64 GuardKeyCapacity = int64(GuardKeys.Num()) * (bUseFixedFineGroups ? VoxelCollisionGroup::MemberCount : 1);
	const int64 MaximumKeys = GuardKeyCapacity + ExplicitData.Num();
	if (MaximumKeys > MAX_int32 || !ReserveDemands(InOutInterest, SourceInterest, int32(MaximumKeys), Error))
	{ InOutInterest.PlanningError = MaximumKeys > MAX_int32 ? TEXT("Oversized: exact demand rows") : MoveTemp(Error); return; }
	const bool bReadiness = InSource.Has(EVoxelStreamingCapability::Readiness);
	const auto AddData = [&InOutInterest, &SourceInterest](const FIntVector& Key) -> FVoxelExactDemand&
	{
		SourceInterest.DataSections.Add(Key);
		FVoxelExactDemand& Demand = InOutInterest.Exact.FindOrAdd(Key);
		Demand.bData = true;
		return Demand;
	};
	for (const FIntVector& Key : ExplicitData)
	{
		FVoxelExactDemand& Demand = AddData(Key);
		Demand.bExact = true;
		Demand.bWarmupData |= bReadiness;
	}
	const auto AddCollisionGuard = [&](const FIntVector& Key)
	{
		FVoxelExactDemand& Demand = AddData(Key);
		Demand.bCollision = true;
		Demand.bMovementCriticalCollision = true;
		Demand.bMovementCriticalData = true;
		Demand.bWarmupData |= bReadiness;
		Demand.bWarmupCollision |= bReadiness;
		SourceInterest.CollisionSections.Add(Key);
	};
	for (const FIntVector& Key : GuardKeys)
	{
		if (!bUseFixedFineGroups)
		{
			AddCollisionGuard(Key);
			continue;
		}
		const FIntVector Anchor = VoxelCollisionGroup::Anchor(Key);
		if (SourceInterest.CollisionSections.Contains(Anchor)) continue;
		for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
		{
			const FIntVector Member = VoxelCollisionGroup::Member(Anchor, Index);
			if (int64(Member.Z) * InterestSectionSide < InManifest.Settings.MaxZ &&
				(int64(Member.Z) + 1) * InterestSectionSide > InManifest.Settings.MinZ)
				AddCollisionGuard(Member);
		}
	}
	if (!BuildSimulationDemand(InSource, InManifest, InOutInterest, Error))
	{
		InOutInterest.PlanningError = MoveTemp(Error);
		return;
	}
	if (bFine && InSource.Has(EVoxelStreamingCapability::Collision))
	{
		// 碰撞跟随当前和准备中的 Fine 驻留窗口；近身保护区仍单独拥有移动优先级。
		int64 AdditionalSections = 0;
		for (const FVoxelFineShardKey& Shard : InFineResidency->GetResidentShards())
		{
			if (!Shard.Validate(Error)) { InOutInterest.PlanningError = MoveTemp(Error); return; }
			const int64 Side = Shard.SideCells / InterestSectionSide;
			AdditionalSections += Side * Side * Side;
			if (AdditionalSections > MAX_int32) { InOutInterest.PlanningError = TEXT("Oversized: Fine collision rows"); return; }
		}
		const int64 DemandCount64 = int64(InOutInterest.Exact.Num()) + AdditionalSections;
		const int64 CollisionCount64 = int64(SourceInterest.CollisionSections.Num()) + AdditionalSections;
		if (DemandCount64 > MAX_int32 || CollisionCount64 > MAX_int32)
		{ InOutInterest.PlanningError = TEXT("Oversized: Fine collision rows"); return; }
		const int32 DemandCount = int32(DemandCount64), CollisionCount = int32(CollisionCount64);
		if (Resources)
		{
			using VoxelGenerationAllocation::AllocatedBytes;
			const uint64 OldBytes = InOutInterest.GetAllocatedBytes();
			const uint64 NewBytes = OldBytes - AllocatedBytes(InOutInterest.Exact) - AllocatedBytes(SourceInterest.CollisionSections) +
				FMath::Max<uint64>(AllocatedBytes(InOutInterest.Exact), VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelExactDemand>(DemandCount)) +
				FMath::Max<uint64>(AllocatedBytes(SourceInterest.CollisionSections), VoxelBoundedAllocation::SetBytes<FIntVector>(CollisionCount));
			const uint64 Peak = OldBytes + NewBytes;
			if (Peak > Resources->Snapshot().Limits.InputBytes)
			{ InOutInterest.PlanningError = TEXT("Oversized: Fine collision allocation peak"); return; }
			if ((!InOutInterest.DemandLease && !Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input, FMath::Max<uint64>(1, Peak), InOutInterest.DemandLease)) ||
				!InOutInterest.DemandLease->Resize(FMath::Max<uint64>(1, Peak)))
			{ InOutInterest.PlanningError = TEXT("CapacityBlocked: Fine collision allocation peak"); return; }
			InOutInterest.Exact.Reserve(DemandCount);
			SourceInterest.CollisionSections.Reserve(CollisionCount);
			check(InOutInterest.GetAllocatedBytes() <= NewBytes);
			const bool bResized = InOutInterest.DemandLease->Resize(FMath::Max<uint64>(1, NewBytes));
			check(bResized);
		}
		for (const FVoxelFineShardKey& Shard : InFineResidency->GetResidentShards())
		{
			const int32 Side = Shard.SideCells / InterestSectionSide;
			const FIntVector Base = Shard.Min / InterestSectionSide;
			const bool bAhead = IsFineEntryAhead(InSource, *InFineResidency, Shard);
			for (int32 Z = 0; Z < Side; ++Z)
			{
				const int32 SectionZ = Base.Z + Z;
				if (int64(SectionZ) * InterestSectionSide >= InManifest.Settings.MaxZ ||
					(int64(SectionZ) + 1) * InterestSectionSide <= InManifest.Settings.MinZ) continue;
				for (int32 Y = 0; Y < Side; ++Y)
				{
					for (int32 X = 0; X < Side; ++X)
					{
						const FIntVector Key = Base + FIntVector(X, Y, Z);
						SourceInterest.CollisionSections.Add(Key);
						FVoxelExactDemand& Demand = InOutInterest.Exact.FindOrAdd(Key);
						Demand.bData = true;
						Demand.bCollision = true;
						const bool bMovement = bAhead || InFineResidency->IsMovementCorridorSection(Key);
						Demand.bMovementCriticalData |= bMovement;
						Demand.bMovementCriticalCollision |= bMovement;
					}
				}
			}
		}
	}
	if (bReadiness)
	{
		for (const FIntVector& Key : SourceInterest.DataSections)
		{
			const FVoxelExactDemand& Demand = InOutInterest.Exact.FindChecked(Key);
			if (!Demand.bWarmupData && !Demand.bWarmupCollision)
			{
				continue;
			}
			FVoxelExactDemand& Warmup = InOutInterest.Warmup.FindOrAdd(Key);
			Warmup.bData = true;
			Warmup.bWarmupData = true;
			Warmup.bWarmupCollision |= Demand.bWarmupCollision || GuardKeys.Contains(Key) || SourceInterest.SimulationSections.Contains(Key);
		}
	}
}

bool FVoxelInterestManager::BuildSimulationDemand(const FVoxelStreamingSource& InSource,
	const FVoxelWorldManifest& InManifest, FVoxelInterestSet& InOutInterest, FString& OutError) const
{
	if (!InSource.Has(EVoxelStreamingCapability::Simulation) || InSource.SimulationRadius <= 0)
	{
		return true;
	}
	TSet<FIntVector> Sections;
	FVoxelFineSpatialCapacity Capacity{Resources, Consumer, EVoxelTerrainResourcePool::Working};
	if (!FVoxelFineSpatial::GatherSweptGuard(FVector(InSource.Center), FVector(InSource.Center), InSource.SimulationRadius,
		InManifest.Settings.MinZ, InManifest.Settings.MaxZ, 262144, Sections, OutError, &Capacity))
	{
		return false;
	}
	FVoxelSourceInterest& SourceInterest = InOutInterest.Sources.FindOrAdd(InSource.Id);
	if (!ReserveDemands(InOutInterest, SourceInterest, Sections.Num(), OutError)) return false;
	SourceInterest.Source = InSource;
	SourceInterest.SimulationSections.Append(Sections);
	for (const FIntVector& Key : Sections)
	{
		SourceInterest.DataSections.Add(Key);
		SourceInterest.CollisionSections.Add(Key);
		FVoxelExactDemand& Demand = InOutInterest.Exact.FindOrAdd(Key);
		Demand.bData = true;
		Demand.bSimulation = true;
		Demand.bCollision = true;
		Demand.bWarmupData |= InSource.Has(EVoxelStreamingCapability::Readiness);
		Demand.bWarmupCollision |= InSource.Has(EVoxelStreamingCapability::Readiness);
	}
	if (CustomModelPaddingCells > 0)
	{
		const int64 Radius = int64(InSource.SimulationRadius) + CustomModelPaddingCells;
		if (Radius > MAX_int32)
		{
			OutError = TEXT("Oversized: custom model simulation collision demand");
			return false;
		}
		TSet<FIntVector> CollisionOwners;
		FVoxelFineSpatialCapacity OwnerCapacity{Resources, Consumer, EVoxelTerrainResourcePool::Working};
		if (!FVoxelFineSpatial::GatherSweptGuard(FVector(InSource.Center), FVector(InSource.Center), int32(Radius),
			InManifest.Settings.MinZ, InManifest.Settings.MaxZ, 262144, CollisionOwners, OutError, &OwnerCapacity) ||
			!ReserveDemands(InOutInterest, SourceInterest, CollisionOwners.Num(), OutError)) return false;
		for (const FIntVector& Key : CollisionOwners)
		{
			SourceInterest.DataSections.Add(Key);
			SourceInterest.CollisionSections.Add(Key);
			FVoxelExactDemand& Demand = InOutInterest.Exact.FindOrAdd(Key);
			Demand.bData = true;
			Demand.bCollision = true;
			Demand.bWarmupData |= InSource.Has(EVoxelStreamingCapability::Readiness);
			Demand.bWarmupCollision |= InSource.Has(EVoxelStreamingCapability::Readiness);
		}
	}
	return true;
}

bool FVoxelInterestManager::BuildFineShardDemand(const FVoxelStreamingSource& InSource,
	const FVoxelFineResidency& InResidency, FVoxelInterestSet& InOutInterest, FString& OutError) const
{
	FVoxelSourceInterest& SourceInterest = InOutInterest.Sources.FindOrAdd(InSource.Id);
	SourceInterest.Source = InSource;
	SourceInterest.FineResidency = InResidency.Capture(OutError);
	if (!SourceInterest.FineResidency) return false;
	SourceInterest.FineBounds = SourceInterest.GetCurrentWindow().Bounds;
	if (SourceInterest.GetPendingWindow().IsSet())
	{
		SourceInterest.FineBounds.Min = SourceInterest.FineBounds.Min.ComponentMin(SourceInterest.GetPendingWindow()->Bounds.Min);
		SourceInterest.FineBounds.Max = SourceInterest.FineBounds.Max.ComponentMax(SourceInterest.GetPendingWindow()->Bounds.Max);
	}
	for (const FVoxelFineShardKey& Key : SourceInterest.GetFineShards())
	{
		if (!Key.Validate(OutError))
		{
			return false;
		}
		FVoxelFineShardDemand& Demand = InOutInterest.FineShardDemands.FindOrAdd(Key);
		++Demand.SourceReferences;
		Demand.bCriticalDependency |= InSource.Has(EVoxelStreamingCapability::Collision) &&
			IsFineEntryAhead(InSource, InResidency, Key);
		const FIntVector First = Key.Min / InterestSectionSide;
		const int32 Count = Key.SideCells / InterestSectionSide;
		for (int32 Z = 0; Z < Count && !Demand.bCriticalDependency; ++Z)
		{
			for (int32 Y = 0; Y < Count && !Demand.bCriticalDependency; ++Y)
			{
				for (int32 X = 0; X < Count; ++X)
				{
					const FIntVector Section = First + FIntVector(X, Y, Z);
				if (InResidency.GetGuard().Contains(Section) || InResidency.IsMovementCorridorSection(Section))
					{
						Demand.bCriticalDependency = true;
						break;
					}
				}
			}
		}
	}
	OutError.Reset();
	return true;
}
