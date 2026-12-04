#include "Voxel/Rendering/VoxelViewManager.h"

#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "HAL/PlatformTLS.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Rendering/VoxelCoarseFootprint.h"
#include "Voxel/Rendering/VoxelMeshClipper.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/VoxelModule.h"

namespace
{
	constexpr int64 InitialPartitionSide = VoxelStreamingGeometry::SpatialBaseSideCells;

	template <typename VisitorType>
	void VisitInitialCoarseBounds(const FVoxelTerrainPublicationInputs& InInputs, VisitorType&& InVisit)
	{
		for (const auto& Geometry : InInputs.Geometry)
		{
			if (!Geometry.Key.IsColumn()) continue;
			FIntVector Min, Max;
			if (Geometry.Key.TryBounds(Geometry.WorldMinZ, Geometry.WorldMaxZ, Min, Max))
				InVisit(Geometry.Key, Min, Max);
		}
	}

	void BuildInitialCoarseExclusions(const FVoxelInterestSet& InInterest,
		TMap<FVoxelTerrainSpatialKey, TArray<FBox>>& OutExclusions, const TAtomic<bool>& InCanceled)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanInitialTerrainPartition);
		VoxelCoarseFootprint::FDisks Disks[2];
		VoxelCoarseFootprint::Gather(InInterest, Disks);

		struct FEdge
		{
			int32 X;
			int32 OuterDelta;
			int32 InnerDelta;
		};
		TArray<FEdge> Edges;
		Edges.Reserve(2 * (Disks[0].Num() + Disks[1].Num()));
		constexpr int64 Side = InitialPartitionSide;
		const auto GridMin = [](int64 Cell) { return VoxelStreamingGeometry::FloorDivide(Cell, Side) * Side; };
		uint8 MaximumSurfaceLevel = 0;
		for (const auto& Page : InInterest.Surface) MaximumSurfaceLevel = FMath::Max(MaximumSurfaceLevel, Page.Level);
		OutExclusions.Reserve(InInterest.PublicationInputs->Surface.Num() + InInterest.PublicationInputs->Macro.Num());
		VisitInitialCoarseBounds(*InInterest.PublicationInputs, [&](const auto& Key, const FIntVector& Min, const FIntVector& Max)
		{
			if (InCanceled.Load()) return;
			const bool bMacro = Key.Representation == EVoxelTerrainRepresentation::Macro;
			TArray<FBox> Boxes;
			// 两层使用相同的最小空间网格，边缘归属与规划器最小页的边界对齐。
			for (int64 Y = GridMin(Min.Y); Y < Max.Y; Y += Side)
			{
				if (InCanceled.Load()) return;
				Edges.Reset();
				const auto AddDiskEdges = [&](const VoxelCoarseFootprint::FDisks& InDisks, const bool bInner)
				{
					for (const auto& Disk : InDisks)
					{
						int64 First, PastLast;
						if (!VoxelStreamingGeometry::TryGetCoarseDiskRow(Disk.Center, Disk.Radius, Y, First, PastLast)) continue;
						const int64 Left = FMath::Max<int64>(First, Min.X);
						const int64 Right = FMath::Min<int64>(PastLast, Max.X);
						if (Left >= Right) continue;
						if (bInner && InInterest.CoarseFailedRootCount > 0)
						{
							// A failed middle-stage root leaves a real vacancy even inside its requested disk.
							int64 X = Left, Begin = Left;
							while (X < Right)
							{
								int64 CoveredTo = X;
								for (uint8 Level = 0; Level <= MaximumSurfaceLevel; ++Level)
								{
									const int64 PageSide = Side << Level;
									const int64 PageX = VoxelStreamingGeometry::FloorDivide(X, PageSide);
									const int64 PageY = VoxelStreamingGeometry::FloorDivide(Y, PageSide);
									if (InInterest.Surface.Contains({FIntPoint(int32(PageX), int32(PageY)), Level}))
									{ CoveredTo = FMath::Min(Right, (PageX + 1) * PageSide); break; }
								}
								if (CoveredTo > X) { X = CoveredTo; continue; }
								if (Begin < X) { Edges.Add({int32(Begin), 0, 1}); Edges.Add({int32(X), 0, -1}); }
								X += Side;
								Begin = X;
							}
							if (Begin < Right) { Edges.Add({int32(Begin), 0, 1}); Edges.Add({int32(Right), 0, -1}); }
							continue;
						}
						Edges.Add({int32(Left), bInner ? 0 : 1, bInner ? 1 : 0});
						Edges.Add({int32(Right), bInner ? 0 : -1, bInner ? -1 : 0});
					}
				};
				AddDiskEdges(Disks[bMacro ? 1 : 0], false);
				if (bMacro) AddDiskEdges(Disks[0], true);
				Edges.Sort([](const FEdge& A, const FEdge& B) { return A.X < B.X; });
				const auto Exclude = [&](int32 Left, int32 Right)
				{
					if (Left >= Right) return;
					Boxes.Emplace(FVector(Left, FMath::Max<int64>(Y, Min.Y), double(Min.Z) - 1),
						FVector(Right, FMath::Min<int64>(Y + Side, Max.Y), double(Max.Z) + 1));
				};
				int32 Outer = 0, Inner = 0, Left = Min.X;
				for (const auto& Edge : Edges)
				{
					if (Outer == 0 || Inner > 0) Exclude(Left, Edge.X);
					Outer += Edge.OuterDelta;
					Inner += Edge.InnerDelta;
					Left = Edge.X;
				}
				if (Outer == 0 || Inner > 0) Exclude(Left, Max.X);
			}
			if (Boxes.IsEmpty()) return;
			VoxelMeshClipper::NormalizeBoxes(Boxes);
			Boxes.Shrink();
			OutExclusions.Add(Key, MoveTemp(Boxes));
		});
	}

	bool HasInitialLayoutSource(const FVoxelInterestSet& InInterest)
	{
		for (const auto& Pair : InInterest.Sources)
		{
			const auto& Source = Pair.Value.Source;
			if (Source.bLocalView && Source.InitialLayoutCenter) return true;
		}
		return false;
	}

	bool HasNewVisualShard(const FVoxelInterestSet& InInterest, const FVoxelInterestSet& InOther)
	{
		for (const auto& Pair : InInterest.FineShardDemands)
		{
			if (Pair.Value.bCollisionOnly) continue;
			const auto* Other = InOther.FineShardDemands.Find(Pair.Key);
			if (!Other || Other->bCollisionOnly) return true;
		}
		return false;
	}

	double BoundInterestOperationEstimate(UVoxelModule& InModule, double& InOutEstimate)
	{
		const auto& Policy = InModule.GetViewSettings().Budget;
		const auto& Frame = InModule.GetTerrainFrameContext();
		// Interest 每次最多占用 0.5ms slice；估计需能进入动态 floor 帧的一个微步。
		// EWMA 的旧尖峰不能永久关闭游标，实际耗时仍由 Finish 与共享 deadline 完整记账。
		const double FrameShare = Frame.IsActive() ? Frame.GetAllocation().TotalMilliseconds * 0.5 : 0.25;
		const double Ceiling = FMath::Min(0.25, FMath::Min(FrameShare,
			FMath::Min(double(Policy.TerrainPublishMilliseconds) * 0.5, double(Policy.PublishOperationEstimateCeilingMilliseconds))));
		const double Floor = FMath::Min(Ceiling, double(Policy.PublishOperationEstimateFloorMilliseconds));
		InOutEstimate = FMath::Clamp(InOutEstimate, Floor, Ceiling);
		return InOutEstimate;
	}

	template<typename PayloadType>
	struct TVoxelInterestReclaimTask
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> TaskLease;
		TSharedPtr<PayloadType, ESPMode::ThreadSafe> Payload;
		void operator()() const
		{
			// 最后一个工作区/不可变根引用只在 Worker 销毁；任务内存也由同一预授予保活。
		}
	};
}

void FVoxelViewManager::ReleaseInputRoot(TSharedPtr<FInterestInputRoot, ESPMode::ThreadSafe>& InRoot)
{
	if (!InRoot) return;
	if (!InRoot.IsUnique()) { InRoot.Reset(); return; }
	TVoxelInterestReclaimTask<FInterestInputRoot> Reclaim{InRoot->ResourceLease, MoveTemp(InRoot)};
	UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(Reclaim));
}

void FVoxelViewManager::ReleaseInterestWorkspace(TSharedPtr<FInterestWorkspace, ESPMode::ThreadSafe>& InWorkspace)
{
	if (!InWorkspace) return;
	TVoxelInterestReclaimTask<FInterestWorkspace> Reclaim{InWorkspace->MetadataLease, MoveTemp(InWorkspace)};
	UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(Reclaim));
}

FVoxelViewManager::FInterestInputRoot& FVoxelViewManager::GetInputRoot()
{
	return const_cast<FInterestInputRoot&>(static_cast<const FVoxelViewManager&>(*this).GetInputRoot());
}

const FVoxelViewManager::FInterestInputRoot& FVoxelViewManager::GetInputRoot() const
{
	if (bRetirementReadScope && RetirementInputRoot) return *RetirementInputRoot;
	if (bCoverageReadScope && CoverageInputRoot) return *CoverageInputRoot;
	return AppliedInputRoot ? *AppliedInputRoot : EmptyInputRoot;
}

void FVoxelViewManager::FInterestPreparationTask::operator()() const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PrepareInterestPublication);
	auto& Work = *Workspace;
	if (Work.bPreparationCanceled.Load()) return;
	const auto& Inputs = *Work.Snapshot->PublicationInputs;
	const auto* Previous = Work.PreviousSnapshot.Get();
	const auto* PreviousFine = Previous ? Previous->FineSections.Get() : nullptr;
	const auto* PreviousPages = Previous && Previous->FinePagePlan ? &Previous->FinePagePlan->Pages : nullptr;
	Work.Root = MakeShared<FInterestInputRoot, ESPMode::ThreadSafe>();
	auto& Root = *Work.Root;
	Root.ResourceLease = Work.MetadataLease;
	Root.bInitialLayout = bInitialLayout;
	if (Root.bInitialLayout && Previous && !Previous->Geometry.IsEmpty() && !HasInitialLayoutSource(*Work.Snapshot) &&
		(HasNewVisualShard(*Work.Snapshot, *Previous) || HasNewVisualShard(*Previous, *Work.Snapshot)))
		Root.bInitialLayout = false;
	if (Root.bInitialLayout)
	{
		Root.InitialFineExclusions.Reserve(Inputs.Fine.Num() + Work.Snapshot->FineShardDemands.Num());
		for (const auto& Section : Inputs.Fine)
		{
			const FVector Min = FVector(Section) * VoxelBlock::Size;
			Root.InitialFineExclusions.Emplace(Min, Min + FVector(VoxelBlock::Size));
		}
		for (const auto& Pair : Work.Snapshot->FineShardDemands)
		{
			if (Pair.Value.bCollisionOnly) continue;
			const FVoxelGenerationBounds Bounds = Pair.Key.Bounds();
			Root.InitialFineExclusions.Emplace(FVector(Bounds.Min), FVector(Bounds.Max));
		}
		VoxelMeshClipper::NormalizeBoxes(Root.InitialFineExclusions);
		Root.InitialFineExclusions.Shrink();
		BuildInitialCoarseExclusions(*Work.Snapshot, Root.InitialCoarseExclusions, Work.bPreparationCanceled);
	}

	struct FChangeSlice
	{
		int32 AddedOffset = 0;
		int32 RemovedOffset = 0;
		int32 AddedCount = 0;
		int32 RemovedCount = 0;
	};
	enum EGroup { Fine, Surface, Macro, Layout, Geometry, GroupCount };
	FChangeSlice Slices[GroupCount];
	const int32 AddedSizes[GroupCount] = {Inputs.Fine.Num(), Inputs.Surface.Num(), Inputs.Macro.Num(), 0, 0};
	const int32 RemovedSizes[GroupCount] = {PreviousFine ? PreviousFine->Num() : 0,
		Previous ? Previous->Surface.Num() : 0, Previous ? Previous->Macro.Num() : 0, PreviousPages ? PreviousPages->Num() : 0, 0};
	for (int32 Index = 1; Index < GroupCount; ++Index)
	{
		Slices[Index].AddedOffset = Slices[Index - 1].AddedOffset + AddedSizes[Index - 1];
		Slices[Index].RemovedOffset = Slices[Index - 1].RemovedOffset + RemovedSizes[Index - 1];
	}
	check(Slices[Geometry].AddedOffset == AddedCapacity && Slices[Geometry].RemovedOffset == RemovedCapacity);
	Work.ChangedCoverage.Reserve(AddedCapacity);
	Work.ChangedCoverage.SetNum(AddedCapacity);
	Work.Retirements.Reserve(RemovedCapacity);
	Work.Retirements.SetNum(RemovedCapacity);
	Work.RetiredShards.Reserve(ShardCapacity);
	Work.ChangedShardOwners.Reserve(ShardCapacity);

	VoxelCoarseFootprint::FDisks OldDisks[2], NewDisks[2];
	if (Previous)
	{
		VoxelCoarseFootprint::Gather(*Previous, OldDisks);
		VoxelCoarseFootprint::Gather(*Work.Snapshot, NewDisks);
	}
	const bool ChangedDisks[] = {OldDisks[0] != NewDisks[0], OldDisks[1] != NewDisks[1]};
	const auto BuildWanted = [&](FChangeSlice& Slice, auto& Wanted, const auto& Desired, const auto* Old, auto&& Group, auto&& MaskChanged)
	{
		Wanted.Reserve(Desired.Num());
		for (const auto& Key : Desired)
		{
			Wanted.Add(Key);
			if (!Old || !Old->Contains(Key) || MaskChanged(Key))
				Work.ChangedCoverage[Slice.AddedOffset + Slice.AddedCount++] = Group(Key);
		}
		if (Old)
		{
			for (const auto& Key : *Old)
			{
				if (!Wanted.Contains(Key)) Work.Retirements[Slice.RemovedOffset + Slice.RemovedCount++] = Group(Key);
			}
		}
	};
	const int64 WorkSize = int64(AddedCapacity) + RemovedCapacity + Inputs.FinePages.Num() + Inputs.FineOwners.Num() + Inputs.Geometry.Num();
	const auto Flags = WorkSize >= 512 ? EParallelForFlags::None : EParallelForFlags::ForceSingleThread;
#if !UE_BUILD_SHIPPING
	const double Started = FPlatformTime::Seconds();
	uint32 GroupThreads[GroupCount]{};
#endif
	ParallelFor(TEXT("VoxelPublicationInputs"), GroupCount, 1, [&](int32 Index)
	{
		if (Work.bPreparationCanceled.Load()) return;
#if !UE_BUILD_SHIPPING
		GroupThreads[Index] = FPlatformTLS::GetCurrentThreadId();
#endif
		auto& Slice = Slices[Index];
		switch (Index)
		{
		case Fine:
			BuildWanted(Slice, Root.FineWanted, Inputs.Fine, PreviousFine,
				[](const FIntVector& Key) { return FVoxelPublishGroupKey{4, Key, 0}; },
				[](const FIntVector&) { return false; });
			break;
		case Surface:
			BuildWanted(Slice, Root.SurfaceWanted, Inputs.Surface, Previous ? &Previous->Surface : nullptr,
				[](const FVoxelSurfaceTileKey& Key) { return FVoxelPublishGroupKey{2, Key.Coordinate, Key.Level}; },
				[&](const FVoxelSurfaceTileKey& Key) { return ChangedDisks[0] && !VoxelCoarseFootprint::SameMask(
					{EVoxelTerrainRepresentation::Surface, {Key.Coordinate.X, Key.Coordinate.Y, 0}, Key.Level}, OldDisks[0], NewDisks[0]); });
			break;
		case Macro:
			BuildWanted(Slice, Root.MacroWanted, Inputs.Macro, Previous ? &Previous->Macro : nullptr,
				[](const FVoxelMacroTileKey& Key) { return FVoxelPublishGroupKey{3, Key.Coordinate, Key.Level}; },
				[&](const FVoxelMacroTileKey& Key) { return ChangedDisks[1] && !VoxelCoarseFootprint::SameMask(
					{EVoxelTerrainRepresentation::Macro, {Key.Coordinate.X, Key.Coordinate.Y, 0}, Key.Level}, OldDisks[1], NewDisks[1]); });
			break;
		case Layout:
			Work.LayoutChanges.Reserve(Inputs.FinePages.Num());
			Root.FinePagePlan.Pages.Reserve(Inputs.FinePages.Num());
			for (const auto& Page : Inputs.FinePages)
			{
				Root.FinePagePlan.Pages.Add(Page);
				if (!PreviousPages || !PreviousPages->Contains(Page)) Work.LayoutChanges.Add(Page);
			}
			if (PreviousPages)
			{
				for (const auto& Page : *PreviousPages)
				{
					if (!Root.FinePagePlan.Pages.Contains(Page))
						Work.Retirements[Slice.RemovedOffset + Slice.RemovedCount++] = {0, Page.Coordinate, Page.Level};
				}
			}
			Root.FinePagePlan.SectionOwners.Reserve(Inputs.FineOwners.Num());
			for (const auto& Pair : Inputs.FineOwners) Root.FinePagePlan.SectionOwners.Add(Pair.Key, Pair.Value);
			break;
		case Geometry:
			Work.ChangedGeometry.Reserve(Inputs.Geometry.Num());
			for (int32 GeometryIndex = 0; GeometryIndex < Inputs.Geometry.Num(); ++GeometryIndex)
			{
				const auto& Row = Inputs.Geometry[GeometryIndex];
				const auto* Old = Previous ? Previous->Geometry.Find(Row.Key) : nullptr;
				if (!Old || !(*Old == Row)) Work.ChangedGeometry.Add(GeometryIndex);
			}
			break;
		}
	}, Flags);

	if (Work.bPreparationCanceled.Load()) return;
	const auto Compact = [&Slices](TArray<FVoxelPublishGroupKey>& Keys, int32 FChangeSlice::* Offset, int32 FChangeSlice::* Count)
	{
		int32 Write = 0;
		for (const auto& Slice : Slices)
		{
			const int32 Read = Slice.*Offset;
			const int32 Num = Slice.*Count;
			if (Write != Read && Num > 0)
				FMemory::Memmove(Keys.GetData() + Write, Keys.GetData() + Read, SIZE_T(Num) * sizeof(FVoxelPublishGroupKey));
			Write += Num;
		}
		Keys.SetNum(Write, EAllowShrinking::No);
	};
	static_assert(std::is_trivially_copyable_v<FVoxelPublishGroupKey>);
	Compact(Work.ChangedCoverage, &FChangeSlice::AddedOffset, &FChangeSlice::AddedCount);
	Compact(Work.Retirements, &FChangeSlice::RemovedOffset, &FChangeSlice::RemovedCount);
#if !UE_BUILD_SHIPPING
	if (Flags != EParallelForFlags::ForceSingleThread)
	{
		static TAtomic<uint64> ParallelPreparations{0};
		const uint64 Count = ++ParallelPreparations;
		if ((Count & (Count - 1)) == 0)
		{
			TArray<uint32, TInlineAllocator<GroupCount>> Threads;
			for (const uint32 Thread : GroupThreads) Threads.AddUnique(Thread);
			UE_LOG(LogTemp, Display, TEXT("Voxel publication inputs prepared: revision=%llu entries=%lld threads=%d prepareMs=%.3f fineSections=%d fineShards=%d initialFineClipBoxes=%d"),
				Work.Snapshot->PublicationRevision, WorkSize, Threads.Num(), (FPlatformTime::Seconds() - Started) * 1000.0,
				Inputs.Fine.Num(), Inputs.FineShards.Num(), Root.InitialFineExclusions.Num());
		}
	}
#endif
	Work.bPreparationComplete.Store(true);
}

bool FVoxelViewManager::BeginInterestWorkspace(TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> InSnapshot)
{
	if (InterestWorkspace || CommittedWorkspaceEvents || !InSnapshot || !InSnapshot->PublicationInputs ||
		InSnapshot->PublicationRevision == 0 || !InSnapshot->FinePagePlan || !InSnapshot->FineSections)
	{
		return false;
	}
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, TaskOwnerId,
		TaskOwnerIncarnation, {}, InSnapshot->PublicationRevision);
	const auto& Inputs = *InSnapshot->PublicationInputs;
	const auto& Current = GetInputRoot();
	const auto* Previous = AppliedInterestSnapshot.Get();
	const int64 AddedCount64 = int64(Inputs.Fine.Num()) + Inputs.Surface.Num() + Inputs.Macro.Num();
	const int64 RemovedCount64 = Previous ? int64(Previous->FineSections ? Previous->FineSections->Num() : 0) +
		Previous->Surface.Num() + Previous->Macro.Num() +
		(Previous->FinePagePlan ? Previous->FinePagePlan->Pages.Num() : 0) : 0;
	const int64 ShardsCount64 = int64(FineShardSlots.Num()) + Current.FineWanted.Num() +
		(AppliedInterestSnapshot ? AppliedInterestSnapshot->FineShardDemands.Num() : 0);
	if (AddedCount64 > MAX_int32 || RemovedCount64 > MAX_int32 || ShardsCount64 > MAX_int32) return false;
	const int32 AddedCount = int32(AddedCount64), RemovedCount = int32(RemovedCount64), ShardsCount = int32(ShardsCount64);
	// 每个潜在实际 Atom/旧事实及新 Wanted 都有失败键槽；容量不足时保留旧 Current，不能先接管后丢事件。
	const int64 RetryCount = AddedCount64 + CoverageIndex.NumRecords() + FineReady.Num() +
		SurfaceReady.Num() + MacroReady.Num() + FineShardOwnershipAtomCapacity + Inputs.MaximumFeedbackSections;
	if (RetryCount > MAX_int32 || !ReserveCoverageIndexRetries(int32(RetryCount))) return false;
	const bool bInitialLayout = !AppliedInputRoot || Current.bInitialLayout;
	uint64 InitialPartitionBytes = 0;
	if (bInitialLayout)
	{
		const int64 SourceCount = InSnapshot->Sources.Num();
		const int64 FineBoxCount = int64(Inputs.Fine.Num()) + InSnapshot->FineShardDemands.Num();
		if (FineBoxCount > MAX_int32) return false;
		InitialPartitionBytes = VoxelBoundedAllocation::ArrayBytes<FBox>(int32(FineBoxCount)) +
			VoxelBoundedAllocation::MapBytes<FVoxelTerrainSpatialKey, TArray<FBox>>(Inputs.Surface.Num() + Inputs.Macro.Num()) +
			VoxelBoundedAllocation::ArrayBytes<FIntVector>(int32(FMath::Min<int64>(MAX_int32, 4 * SourceCount)));
		VisitInitialCoarseBounds(Inputs, [&](const auto&, const FIntVector& Min, const FIntVector& Max)
		{
			const int64 Rows = (int64(Max.Y) - Min.Y + InitialPartitionSide - 1) / InitialPartitionSide + 1;
			const int64 SpansPerDisk = InSnapshot->CoarseFailedRootCount > 0 ? FMath::Min<int64>(int64(Inputs.Surface.Num()) + 1, Rows + 1) : 1;
			const int64 MaximumBoxes = Rows * (2 * SourceCount * (1 + SpansPerDisk) + 1);
			InitialPartitionBytes += 2 * VoxelBoundedAllocation::ArrayBytes<FBox>(int32(FMath::Min<int64>(MAX_int32, MaximumBoxes)));
		});
	}
	const uint64 Bytes = InitialPartitionBytes + VoxelBoundedAllocation::SharedBytes<FInterestWorkspace>() +
		2 * VoxelBoundedAllocation::ArrayBytes<VoxelCoarseFootprint::FDisk>(InSnapshot->Sources.Num()) +
		2 * VoxelBoundedAllocation::ArrayBytes<VoxelCoarseFootprint::FDisk>(AppliedInterestSnapshot ? AppliedInterestSnapshot->Sources.Num() : 0) +
		VoxelBoundedAllocation::SharedBytes<FInterestInputRoot>() +
		VoxelBoundedAllocation::TaskBytes<TVoxelInterestReclaimTask<FInterestWorkspace>>() +
		VoxelBoundedAllocation::TaskBytes<TVoxelInterestReclaimTask<FInterestInputRoot>>() +
		VoxelBoundedAllocation::TaskBytes<FInterestPreparationTask>() +
		VoxelBoundedAllocation::SetBytes<FIntVector>(Inputs.Fine.Num()) +
		VoxelBoundedAllocation::SetBytes<FVoxelSurfaceTileKey>(Inputs.Surface.Num()) +
		VoxelBoundedAllocation::SetBytes<FVoxelMacroTileKey>(Inputs.Macro.Num()) +
		VoxelBoundedAllocation::SetBytes<FVoxelFinePageKey>(Inputs.FinePages.Num()) +
		VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelFinePageKey>(Inputs.FineOwners.Num()) +
		VoxelBoundedAllocation::ArrayBytes<FVoxelPublishGroupKey>(AddedCount) +
		VoxelBoundedAllocation::ArrayBytes<FVoxelPublishGroupKey>(RemovedCount) +
		VoxelBoundedAllocation::ArrayBytes<FVoxelFinePageKey>(Inputs.FinePages.Num()) +
		VoxelBoundedAllocation::ArrayBytes<int32>(Inputs.Geometry.Num()) +
		2 * VoxelBoundedAllocation::ArrayBytes<FVoxelFineShardKey>(ShardsCount);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	if (!Scheduler.GetTerrainResources()->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
		Bytes, Lease)) return false;
	InterestWorkspace = MakeShared<FInterestWorkspace, ESPMode::ThreadSafe>();
	InterestWorkspace->MetadataLease = MoveTemp(Lease);
	InterestWorkspace->Snapshot = MoveTemp(InSnapshot);
	InterestWorkspace->PreviousSnapshot = AppliedInterestSnapshot;
	InterestWorkspace->Phase = 11;
	PendingInterestSnapshot = InterestWorkspace->Snapshot;
	PendingPublicationInputs = PendingInterestSnapshot->PublicationInputs;
	PendingInterestRevision = PendingInterestSnapshot->PublicationRevision;
	InterestInputPhase = InterestInputCursor = 0;
	UE::Tasks::Launch(UE_SOURCE_LOCATION, FInterestPreparationTask{
		InterestWorkspace, AddedCount, RemovedCount, ShardsCount, bInitialLayout});
	return true;
}

void FVoxelViewManager::AdvanceInterestWorkspace(const double InDeadline)
{
	if (!InterestWorkspace) return;
	auto& Workspace = *InterestWorkspace;
	if (!Workspace.bPreparationComplete.Load()) return;
	if (Workspace.HierarchyAdmission != EVoxelTerrainResourceAdmission::Granted &&
		Workspace.HierarchyAdmission != EVoxelTerrainResourceAdmission::CapacityBlocked) return;
	if (Workspace.bWaitingHierarchyCapacity)
	{
		const auto Owner = Module.GetRuntime()->GetChangeHierarchy().GetControlConsumer();
		uint64 Version = 0;
		if (!Scheduler.GetRuntimeResources()->TryGetReleaseVersionExcludingOwner(Owner, Version) ||
			Version <= Workspace.HierarchyCapacityVersion) return;
		Workspace.bWaitingHierarchyCapacity = false;
	}
	const auto& Inputs = *Workspace.Snapshot->PublicationInputs;
	const auto NextPhase = [&Workspace] { ++Workspace.Phase; Workspace.Cursor = 0; };
	for (int32 Work = 0; Work < 8192 && Workspace.Phase < 13 && FPlatformTime::Seconds() < InDeadline; ++Work)
	{
		const double Start = FPlatformTime::Seconds();
		if (!TerrainFrameBudget.TryStart(EVoxelPublishPhase::Plan, Start, BoundInterestOperationEstimate(Module, InterestMicrostepEstimateMilliseconds))) return;
		bool bStop = false;
		switch (Workspace.Phase)
		{
		case 11:
			if (Workspace.Cursor >= FineShardSlotOrder.GetMaxIndex()) { NextPhase(); break; }
			for (int32 Batch = 0; Batch < 32 && Workspace.Cursor < FineShardSlotOrder.GetMaxIndex(); ++Batch)
			{
				const int32 Index = Workspace.Cursor++;
				if (!FineShardSlotOrder.IsValidIndex(Index)) continue;
				const auto& Key = FineShardSlotOrder[Index];
				if (!Workspace.Snapshot->FineShardDemands.Contains(Key))
				{
					if (Key.SideCells != VoxelBlock::Size || !Workspace.Root->FineWanted.Contains(Key.Min / VoxelBlock::Size))
						Workspace.RetiredShards.Add(Key);
				}
				else if (AppliedInterestSnapshot && AppliedInterestSnapshot->FineShardOwners.FindRef(Key) != Workspace.Snapshot->FineShardOwners.FindRef(Key))
					Workspace.ChangedShardOwners.Add(Key);
			}
			break;
		case 12:
			if (!Workspace.ChangedGeometry.IsValidIndex(Workspace.Cursor)) { NextPhase(); break; }
			{
				const auto& Geometry = Inputs.Geometry[Workspace.ChangedGeometry[Workspace.Cursor]];
				auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
				const auto Owner = Hierarchy.GetControlConsumer();
				const uint64 Before = Scheduler.GetRuntimeResources()->ReleaseVersionExcludingOwner(Owner);
				FString Error;
				if (!Hierarchy.RegisterGeometry(Geometry, Error))
				{
					Workspace.HierarchyAdmission = Hierarchy.GetLastResourceAdmission();
					Workspace.bWaitingHierarchyCapacity = Workspace.HierarchyAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked;
					Workspace.HierarchyCapacityVersion = Before;
					bStop = true;
					if (Workspace.bWaitingHierarchyCapacity)
					{
						const auto Capacity = Scheduler.GetRuntimeResources()->Snapshot();
						UE_LOG(LogTemp, Display,
							TEXT("Voxel interest hierarchy waiting: cursor=%d/%d representation=%d coordinate=%s level=%u input=%llu/%llu metadata=%llu handles=%llu leases=%d splits=%d release=%llu reason=%s"),
							Workspace.Cursor, Workspace.ChangedGeometry.Num(), int32(Geometry.Key.Representation), *Geometry.Key.Coordinate.ToString(),
							uint32(Geometry.Key.Level), Capacity.Used[int32(EVoxelTerrainResourcePool::Input)], Capacity.Limits.InputBytes,
							Capacity.LedgerMetadataBytes, Capacity.LeaseHandleBytes, Capacity.LeaseCount, Capacity.ReservedSplitCount,
							Before, *Error);
					}
					if (!Workspace.bWaitingHierarchyCapacity)
						UE_LOG(LogTemp, Error, TEXT("Voxel interest geometry rejected before commit: %s"), *Error);
				}
				else
				{
					Workspace.HierarchyAdmission = EVoxelTerrainResourceAdmission::Granted;
					++Workspace.Cursor;
				}
			}
			break;
		}
		const double End = FPlatformTime::Seconds();
		InterestMicrostepEstimateMilliseconds = FMath::Lerp(InterestMicrostepEstimateMilliseconds, FMath::Max(0.001, (End - Start) * 1000.0), 0.15);
		TerrainFrameBudget.Finish(EVoxelPublishPhase::Plan, Start, End);
		InterestInputPhase = Workspace.Phase;
		InterestInputCursor = Workspace.Cursor;
		if (bStop) return;
	}
}

bool FVoxelViewManager::TryCommitInterestRoot()
{
	if (!InterestWorkspace || InterestWorkspace->Phase != 13 || CommittedWorkspaceEvents || InitialLayoutContinuation.IsValid()) return false;
	const auto Latest = InterestWorkspace->Snapshot;
	if (!Latest || !Module.CanCommitTerrainInterest(*Latest))
	{
		if (Latest) Module.AbandonTerrainInterest(*Latest);
		CancelInterestWorkspace();
		return false;
	}
	const double Start = FPlatformTime::Seconds();
	if (!TerrainFrameBudget.TryStart(EVoxelPublishPhase::Plan, Start, BoundInterestOperationEstimate(Module, InterestMicrostepEstimateMilliseconds))) return false;
	if (!HasInitialLayoutSource(*Latest) &&
		InterestWorkspace->PreviousSnapshot && !InterestWorkspace->PreviousSnapshot->Geometry.IsEmpty() &&
		(!InterestWorkspace->ChangedGeometry.IsEmpty() || !InterestWorkspace->ChangedCoverage.IsEmpty() ||
			!InterestWorkspace->Retirements.IsEmpty() || !InterestWorkspace->LayoutChanges.IsEmpty()))
	{
		InterestWorkspace->Root->bInitialLayout = false;
	}
	// 同一次GT步骤交换全部Wanted、根索引、布局与查询快照。
	auto Previous = MoveTemp(AppliedInputRoot);
	AppliedInputRoot = MoveTemp(InterestWorkspace->Root);
	Publisher->GetTerrainRenderer().SetDynamicFineCoverage(!AppliedInputRoot->bInitialLayout);
	AppliedInterestSnapshot = Latest;
	AppliedInterestRevision = Latest->PublicationRevision;
	Admissions = Latest->Admissions;
	AdmissionPriorities = Latest->AdmissionPriorities;
	FinePageLayoutRevision = Latest->LayoutRevision;
	InterestWorkspace->Phase = InterestWorkspace->Cursor = 0;
	CommittedWorkspaceEvents = MoveTemp(InterestWorkspace);
	PendingInterestSnapshot.Reset();
	PendingPublicationInputs.Reset();
	PendingInterestRevision = 0;
	bTaskPrioritiesDirty = true;
	bTerrainBuildStageDirty = true;
	Publisher->InvalidatePriorities();
	Module.CommitTerrainInterest(Latest);
	ReleaseInputRoot(Previous);
	TerrainFrameBudget.Finish(EVoxelPublishPhase::Plan, Start, FPlatformTime::Seconds());
	return true;
}

void FVoxelViewManager::CancelInterestWorkspace()
{
	if (InterestWorkspace) InterestWorkspace->bPreparationCanceled.Store(true);
	ReleaseInterestWorkspace(InterestWorkspace);
	PendingInterestSnapshot.Reset();
	PendingPublicationInputs.Reset();
	PendingInterestRevision = 0;
}

void FVoxelViewManager::AdvanceCommittedInterestEvents(const double InDeadline)
{
	if (!CommittedWorkspaceEvents) return;
	auto& Events = *CommittedWorkspaceEvents;
	const auto Next = [&Events] { ++Events.Phase; Events.Cursor = 0; };
	const auto Visit = [&Events, &Next](const auto& Values, auto&& Operation)
	{
		if (!Values.IsValidIndex(Events.Cursor)) { Next(); return; }
		Operation(Values[Events.Cursor++]);
	};
	for (int32 Work = 0; Work < 8192 && FPlatformTime::Seconds() < InDeadline; ++Work)
	{
		const double Start = FPlatformTime::Seconds();
		if (!TerrainFrameBudget.TryStart(EVoxelPublishPhase::Plan, Start, BoundInterestOperationEstimate(Module, InterestMicrostepEstimateMilliseconds))) return;
		switch (Events.Phase)
		{
		case 0:
			Visit(Events.ChangedCoverage, [this](const FVoxelPublishGroupKey& Key)
			{
				if (Key.Representation == 4) { OnFineOwnershipChanged(Key.Coordinate); IndexCoverage(FVoxelViewKey{Key.Coordinate, 0}); MarkCoverageDirty(FineCoverageRect(Key.Coordinate)); }
				else if (Key.Representation == 2)
				{
					RefreshCoarseFootprint({EVoxelTerrainRepresentation::Surface, Key.Coordinate, Key.Level});
					const FVoxelSurfaceTileKey Spatial{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level};
					IndexCoverage(Spatial);
					MarkCoverageDirty(SurfaceCoverageRect(Spatial));
				}
				else if (Key.Representation == 3)
				{
					RefreshCoarseFootprint({EVoxelTerrainRepresentation::Macro, Key.Coordinate, Key.Level});
					const FVoxelMacroTileKey Spatial{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level};
					IndexCoverage(Spatial);
					MarkCoverageDirty(MacroCoverageRect(Spatial));
				}
			});
			break;
		case 1:
			Visit(Events.Retirements, [this](const FVoxelPublishGroupKey& Key)
			{
				const double Now = FPlatformTime::Seconds();
				QueueRetirement(Key);
				if (Key.Representation == 0) RetireFinePageLayoutState({Key.Coordinate, Key.Level});
				else if (Key.Representation == 4) { OnFineOwnershipChanged(Key.Coordinate); FineLastWanted.Add(Key.Coordinate, Now); IndexCoverage(FVoxelViewKey{Key.Coordinate, 0}); MarkCoverageDirty(FineCoverageRect(Key.Coordinate)); }
				else if (Key.Representation == 2) { const FVoxelSurfaceTileKey Spatial{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level}; SurfaceLastWanted.Add(Spatial, Now); IndexCoverage(Spatial); MarkCoverageDirty(SurfaceCoverageRect(Spatial)); }
				else if (Key.Representation == 3) { const FVoxelMacroTileKey Spatial{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level}; MacroLastWanted.Add(Spatial, Now); IndexCoverage(Spatial); MarkCoverageDirty(MacroCoverageRect(Spatial)); }
			});
			break;
		case 2:
			Visit(Events.LayoutChanges, [this](const FVoxelFinePageKey& Key) { InvalidateFinePageLayout(Key); });
			break;
		case 3:
			Visit(Events.RetiredShards, [this](const FVoxelFineShardKey& Key)
			{
				if (!IsFineShardWantedByAnyWindow(Key)) RetireFineShard(Key);
			});
			break;
		case 4:
			Visit(Events.ChangedShardOwners, [this](const FVoxelFineShardKey& Key)
			{
				OnOwnershipChanged(Key);
			});
			break;
		case 5:
			Visit(Events.ChangedGeometry, [this, &Events](const int32 Index)
			{
				const auto& Geometry = Events.Snapshot->PublicationInputs->Geometry[Index];
				FIntVector Min, Max;
				if (Geometry.Key.TryBounds(Geometry.WorldMinZ, Geometry.WorldMaxZ, Min, Max)) MarkCoverageDirty({FIntPoint(Min.X, Min.Y), FIntPoint(Max.X, Max.Y)});
				bHeightfieldTopologyDirty |= Geometry.Key.IsColumn();
			});
			break;
		default:
			CancelStaleViewTasks();
			ReleaseInterestWorkspace(CommittedWorkspaceEvents);
			TerrainFrameBudget.Finish(EVoxelPublishPhase::Plan, Start, FPlatformTime::Seconds());
			return;
		}
		TerrainFrameBudget.Finish(EVoxelPublishPhase::Plan, Start, FPlatformTime::Seconds());
	}
}
