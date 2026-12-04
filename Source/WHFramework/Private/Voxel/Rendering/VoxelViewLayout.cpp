#include "Voxel/Rendering/VoxelViewManager.h"

#include "Misc/ScopeExit.h"
#include "HAL/IConsoleManager.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Rendering/VoxelCoarseFootprint.h"
#include "Voxel/Rendering/VoxelCoveragePartition.h"
#include "Voxel/Rendering/VoxelMacroTerrain.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/VoxelModule.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"

void FVoxelViewManager::RestorePublicationGroups()
{
	for (const auto& Pair : ActiveCoveragePublishGroups)
	{
		const FGuid* Existing = OpenPublishGroups.Find(Pair.Key);
		check(!Existing || *Existing == Pair.Value);
		OpenPublishGroups.Add(Pair.Key, Pair.Value);
	}
	ActiveCoveragePublishGroups.Reset();
}

FVoxelGameThreadContinuation FVoxelViewManager::PublishTerrainLayoutSteps(FPublicationLayout InLayout)
{
	const double ResolveStart = FPlatformTime::Seconds();
	const auto ContentSnapshot = Module.GetRuntime()->GetChangeHierarchy().CaptureVersionSnapshot();
	FPublicationSources Sources;
	const bool bInitialLayout = GetInputRoot().bInitialLayout;

#if !UE_BUILD_SHIPPING
	const auto PresentedFine = CapturePresentedSnapshot();
	const auto& TargetTerrainNodes = InLayout.TargetTerrainNodes;
	TArray<FVoxelViewKey, TInlineAllocator<2>> PointHandoffKeys;
	TSet<FVoxelViewKey> PointReadyTargets;
	if (FPlatformTime::Seconds() >= NextPointHandoffLog)
	{
		for (const auto& Pair : GetViewInterest().Sources)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			const auto& Source = Pair.Value.Source;
			if (!Source.bLocalView || !Source.Has(EVoxelStreamingCapability::FineVisual) || Source.Has(EVoxelStreamingCapability::LocalRefinement))
				continue;
			const auto AddPoint = [&](const FIntVector& Cell)
			{
				PointHandoffKeys.AddUnique(
					{FIntVector(VoxelGeneration::FloorDivide(Cell.X, VoxelBlock::Size), VoxelGeneration::FloorDivide(Cell.Y, VoxelBlock::Size),
						VoxelGeneration::FloorDivide(Cell.Z, VoxelBlock::Size)),
						0});
			};
			AddPoint(Source.Center);
			FVoxelNaturalColumnEntryPtr Column;
			if (Module.GetGenerationCache() && Module.GetGenerationCache()->FindNaturalColumn(FIntPoint(Source.Center.X, Source.Center.Y), Column))
				AddPoint(FIntVector(Source.Center.X, Source.Center.Y, Column->Column.SurfaceZ));
			break;
		}
		for (const auto& Key : PointHandoffKeys)
			if (TargetTerrainNodes.Contains(Key))
				PointReadyTargets.Add(Key);
		NextPointHandoffLog = FPlatformTime::Seconds() + 5.0;
	}
#endif
	const double PlanMilliseconds = (ResolveStart - InLayout.PlanningStartedSeconds) * 1000.0;
	bHeightfieldTopologyDirty = false;

#if !UE_BUILD_SHIPPING
	for (const auto& Key : PointHandoffKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		UE_LOG(LogTemp, Display,
			TEXT(
				"Voxel point handoff: section=%s ready=%d desired=%d readyTarget=%d target=%d owned=%d presented=%d"),
			*Key.Coordinate.ToString(), FineReady.Contains(Key.Coordinate), GetInputRoot().FineWanted.Contains(Key.Coordinate), PointReadyTargets.Contains(Key),
			TargetTerrainNodes.Contains(Key),
			VisibleTerrainNodes.Contains(Key), IsFineCoverageReady(Key.Coordinate, PresentedFine.Get()));
	}
#endif
	auto& RecheckCoverageRects = Sources.RecheckCoverageRects;
	// 移动时近景由同一原生提交中的 Atom 树裁切，不把上一帧的近景洞写回粗层源。
	const double BoxesMilliseconds = (FPlatformTime::Seconds() - ResolveStart) * 1000.0;
	if (bInitialLayout)
		co_await PublishInitialSourcesSteps(InLayout, Sources);
	else
		co_await PublishDynamicSourcesSteps(InLayout, Sources);
	const double SourcesMilliseconds = (FPlatformTime::Seconds() - ResolveStart) * 1000.0 - BoxesMilliseconds;
	TFunction<void()> OnPublishCommitted = [this, Incarnation = TaskOwnerIncarnation, Recheck = MoveTemp(RecheckCoverageRects)]() mutable
	{
		if (Incarnation != TaskOwnerIncarnation || Recheck.IsEmpty()) return;
		DeferredCoverageCallbacks.Enqueue({{}, RecheckPublishedCoverageSteps(Incarnation, MoveTemp(Recheck))});
	};
	TMap<FVoxelTerrainSpatialKey, FVoxelTerrainGeometryMetrics> GeneratedForCommit;
	for (const auto& Group : ActiveCoveragePublishGroups)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (Group.Key.Representation == 0 || Group.Key.Representation > 3)
			continue;
		const auto Representation = static_cast<EVoxelTerrainRepresentation>(Group.Key.Representation + 1);
		const FVoxelTerrainSpatialKey Key{Representation, Group.Key.Coordinate, Group.Key.Level};
		if (const auto* Metrics = GeometryMetrics.Find(Key))
			GeneratedForCommit.Add(Key, *Metrics);
	}
	TFunction<void(TConstArrayView<FVoxelPublishGroupKey>)> OnGroupCommitted =
		[this, Incarnation = TaskOwnerIncarnation, Generated = MoveTemp(GeneratedForCommit), bInitialLayout](TConstArrayView<FVoxelPublishGroupKey> Keys)
	{
		if (Incarnation != TaskOwnerIncarnation) return;
		bTerrainBuildStageDirty = true;
		for (const FVoxelPublishGroupKey& Key : Keys)
		{
			if (Key.Representation >= 2 && Key.Representation <= 3)
			{
				const FVoxelTerrainSpatialKey Spatial{static_cast<EVoxelTerrainRepresentation>(Key.Representation + 1), Key.Coordinate, Key.Level};
				if (!bInitialLayout)
				{
					const FIntPoint XY(Key.Coordinate.X, Key.Coordinate.Y);
					MarkCoverageDirty(Key.Representation == 2 ? SurfaceCoverageRect({XY, Key.Level}) : MacroCoverageRect({XY, Key.Level}));
				}
				FVoxelViewSourceId SourceId = Key.Representation == 2 ? SurfaceSources.FindRef({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level})
														  : MacroSources.FindRef({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
				if (const auto* Metrics = Generated.Find(Spatial))
				{
					auto Presented = *Metrics;
					Presented.bPresented = Publisher->GetPresentedSourceMeshCost(SourceId, Presented.Vertices, Presented.Triangles, Presented.MeshBytes);
					if (Presented.bPresented)
						PresentedGeometryMetrics.Add(Spatial, Presented);
					else
						PresentedGeometryMetrics.Remove(Spatial);
				}
				else if (!SourceId || Publisher->IsHidden(SourceId))
					PresentedGeometryMetrics.Remove(Spatial);
			}
		}
	};
	for (auto It = ActiveCoveragePublishGroups.CreateIterator(); It; ++It)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		Publisher->SetOwnershipChanged(It.Value(), false, bInitialLayout);
		if (Publisher->DiscardUnchangedGroup(It.Value()))
			It.RemoveCurrent();
	}
	if (ActiveCoveragePublishGroups.IsEmpty())
	{
		OnPublishCommitted();
	}
	else
	{
		TArray<FGuid> Handles;
		Handles.Reserve(ActiveCoveragePublishGroups.Num());
		for (const auto& Pair : ActiveCoveragePublishGroups) Handles.Add(Pair.Value);
		Publisher->SetCommitCallbacks(MoveTemp(OnPublishCommitted), MoveTemp(OnGroupCommitted), Handles);
		const FVoxelCoverageIndex FrozenCoverage = bInitialLayout ? FVoxelCoverageIndex{} : CoverageIndex;
		const FVoxelCoverageIndex FrozenHeightfield = bInitialLayout ? FVoxelCoverageIndex{} : HeightfieldCoverageIndex;
		VoxelCoarseFootprint::FDisks FrozenDisks[2];
		if (!bInitialLayout) VoxelCoarseFootprint::Gather(GetViewInterest(), FrozenDisks);
		const TWeakPtr<FInterestInputRoot, ESPMode::ThreadSafe> InitialPartition = bInitialLayout ?
			(bCoverageReadScope && CoverageInputRoot ? CoverageInputRoot : AppliedInputRoot) : nullptr;
		for (const auto& Pair : ActiveCoveragePublishGroups)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			const auto Bounds = FVoxelPublishGroupPlanner::OwnershipBounds(Pair.Key, Module.BlockSize(), Module.GetViewSettings().Lod);
			FVoxelGenerationBounds GuardBounds;
			if (Bounds.IsValid)
			{
				const bool bVolume = Pair.Key.Representation <= 1;
				const int32 MinZ = bVolume ? FMath::FloorToInt(Bounds.Min.Z / Module.BlockSize()) - 1 : MIN_int32 + 1;
				const int32 MaxZ = bVolume ? FMath::CeilToInt(Bounds.Max.Z / Module.BlockSize()) + 1 : MAX_int32;
				GuardBounds = {
					FIntVector(FMath::FloorToInt(Bounds.Min.X / Module.BlockSize()) - 1, FMath::FloorToInt(Bounds.Min.Y / Module.BlockSize()) - 1, MinZ),
					FIntVector(FMath::CeilToInt(Bounds.Max.X / Module.BlockSize()) + 1, FMath::CeilToInt(Bounds.Max.Y / Module.BlockSize()) + 1, MaxZ)};
			}
			const uint64 Epoch = WorldEpoch;
			const FVoxelGenerationBounds DependencyBounds = Bounds.IsValid ? FVoxelGenerationBounds{
				FIntVector(FMath::FloorToInt(Bounds.Min.X / Module.BlockSize()), FMath::FloorToInt(Bounds.Min.Y / Module.BlockSize()),
					Pair.Key.Representation <= 1 ? FMath::FloorToInt(Bounds.Min.Z / Module.BlockSize()) : Module.GetManifest().Settings.MinZ),
				FIntVector(FMath::CeilToInt(Bounds.Max.X / Module.BlockSize()), FMath::CeilToInt(Bounds.Max.Y / Module.BlockSize()),
					Pair.Key.Representation <= 1 ? FMath::CeilToInt(Bounds.Max.Z / Module.BlockSize()) : Module.GetManifest().Settings.MaxZ)} : FVoxelGenerationBounds{};
			const auto& Key = Pair.Key;
			const bool bDynamicCoarse = !bInitialLayout && Key.Representation >= 2 && Key.Representation <= 3;
			const FVoxelTerrainSpatialKey CoarseKey = bDynamicCoarse ?
				FVoxelTerrainSpatialKey{static_cast<EVoxelTerrainRepresentation>(Key.Representation + 1), Key.Coordinate, Key.Level} :
				FVoxelTerrainSpatialKey{};
			Publisher->SetValidation(Pair.Value,
				[this, Epoch, ContentSnapshot, DependencyBounds, GuardBounds, Frozen = bDynamicCoarse ? FrozenHeightfield : FrozenCoverage,
					bInitialLayout, InitialPartition, bDynamicCoarse, CoarseKey, FrozenDisks]
				{
					if (Epoch != WorldEpoch) return false;
					const FVoxelCoverageIndex& CurrentCoverage = bDynamicCoarse ? HeightfieldCoverageIndex : CoverageIndex;
					const bool bPartitionCurrent = bInitialLayout ? InitialPartition.IsValid() && AppliedInputRoot == InitialPartition.Pin() :
						!GuardBounds.IsValid() || CurrentCoverage.IsRangeCurrent(Frozen, GuardBounds.Min, GuardBounds.Max);
					if (!bPartitionCurrent) return false;
					if (bDynamicCoarse)
					{
						// 精细 Atom 由原生呈现树实时裁切。粗层只验证本列的地形输入和两层圆形遮罩。
						VoxelCoarseFootprint::FDisks CurrentDisks[2];
						VoxelCoarseFootprint::Gather(GetViewInterest(), CurrentDisks);
						for (int32 Stage = 0; Stage < 2; ++Stage)
						{
							if (FrozenDisks[Stage] != CurrentDisks[Stage] &&
								!VoxelCoarseFootprint::SameMask(CoarseKey, FrozenDisks[Stage], CurrentDisks[Stage])) return false;
						}
					}
					return !DependencyBounds.IsValid() ||
						Module.GetRuntime()->GetChangeHierarchy().IsVersionSnapshotCurrent(ContentSnapshot, DependencyBounds);
				});
			if (!Publisher->CommitGroup(Pair.Value))
				MarkPublishGroupCoverageDirty(Pair.Key);
		}
		ActiveCoveragePublishGroups.Reset();
	}
	const double Now = FPlatformTime::Seconds();
	if (IConsoleManager::Get().FindConsoleVariable(TEXT("wh.Voxel.DebugRepresentation"))->GetInt() > 0 && Now >= NextTimingLog)
	{
		UE_LOG(LogTemp, Display, TEXT("Voxel layout phase wall ms: plan=%.3f masksAndTopology=%.3f sources=%.3f commit=%.3f"), PlanMilliseconds, BoxesMilliseconds,
			SourcesMilliseconds, (Now - ResolveStart) * 1000.0 - BoxesMilliseconds - SourcesMilliseconds);
		NextTimingLog = Now + 5.0;
	}
}

FVoxelGameThreadContinuation FVoxelViewManager::GatherPresentedCoarseSpansSteps(const IVoxelTerrainPresentedSnapshot& Snapshot, const FVoxelCoverageRect& Rect,
	TArray<FBox>& Spans) const
{
	const FBox Area(FVector(Rect.Min.X, Rect.Min.Y, -1.e12), FVector(Rect.Max.X, Rect.Max.Y, 1.e12));
	VoxelCoarseFootprint::FDisks Disks[2];
	VoxelCoarseFootprint::Gather(GetViewInterest(), Disks);
	const auto GatherRequestedSpans = [&](const FVoxelTerrainSpatialKey& Spatial, const FGuid& Source, TArray<FBox>& Requested)
	{
		const FIntPoint Coordinate(Spatial.Coordinate.X, Spatial.Coordinate.Y);
		if (Spatial.Representation == EVoxelTerrainRepresentation::Surface)
		{
			const FVoxelSurfaceTileKey Key{Coordinate, Spatial.Level};
			if (!GetInputRoot().SurfaceWanted.Contains(Key) || SurfaceSources.FindRef(Key).Value != Source) return;
		}
		else if (Spatial.Representation == EVoxelTerrainRepresentation::Macro)
		{
			const FVoxelMacroTileKey Key{Coordinate, Spatial.Level};
			if (!GetInputRoot().MacroWanted.Contains(Key) || MacroSources.FindRef(Key).Value != Source) return;
		}
		else return;
		VoxelCoarseFootprint::Append(Spatial, Disks[VoxelStreamingGeometry::CoarseStageIndex(Spatial.Representation)], true, Requested);
	};
	co_await Snapshot.AppendCoarseColumnFootprintsSteps(Area, GatherRequestedSpans, Spans);
}

FVoxelGameThreadContinuation FVoxelViewManager::PublishDynamicSourcesSteps(FPublicationLayout& InLayout, FPublicationSources& InSources)
{
	check(!GetInputRoot().bInitialLayout);
	const auto& LocalSurfaceKeys = InLayout.LocalSurfaceKeys;
	const auto& LocalMacroKeys = InLayout.LocalMacroKeys;
	auto& RecheckCoverageRects = InSources.RecheckCoverageRects;

	VoxelCoarseFootprint::FDisks Disks[2];
	VoxelCoarseFootprint::Gather(GetViewInterest(), Disks);
	auto AllDisks = Disks[0];
	AllDisks.Append(Disks[1]);
	const auto WantedExclusions = [&](const FVoxelTerrainSpatialKey Spatial, const FVoxelViewSourceId Source,
		const FVoxelCoverageRect& Rect, TArray<FBox>& Exclusions) -> FVoxelGameThreadContinuation
	{
		const int32 Stage = VoxelStreamingGeometry::CoarseStageIndex(Spatial.Representation);
		VoxelCoarseFootprint::Append(Spatial, Disks[Stage], false, Exclusions);
		if (Exclusions.IsEmpty()) co_return;
		// 裁切区域已经位于本层全部视域之外。只有另一粗层仍请求的列需要等待交接，
		// 因此远景外缘可以跳过对本层每个裁切盒和保留盒的逐对比较。
		static_assert(VoxelStreamingGeometry::CoarseStageCount == 2);
		TArray<FBox> WorldDomain;
		VoxelCoarseFootprint::Append(Spatial, Disks[1 - Stage], true, WorldDomain);
		if (WorldDomain.IsEmpty()) co_return;
		const auto Snapshot = Publisher->GetTerrainRenderer().CapturePresentedSnapshot();
		if (!Snapshot || Snapshot->GetWorldEpoch() != WorldEpoch) co_return;
		const auto Project = [](const FBox& Box) -> FVoxelCoverageRegion
		{
			return {{int32(Box.Min.X), int32(Box.Min.Y), 0}, {int32(Box.Max.X), int32(Box.Max.Y), 1}};
		};
		TArray<FVoxelCoverageRegion> Previous;
		for (const FBox& Cut : Exclusions)
		{
			for (const FBox& Domain : WorldDomain)
			{
				co_await FVoxelGameThreadContinuation::Yield();
				const FBox Overlap = Cut.Overlap(Domain);
				if (!Overlap.IsValid || Overlap.GetVolume() <= 0.0) continue;
				TArray<FBox> Presented;
				Snapshot->AppendCoarseColumnFootprint(Spatial, Source.Value, Overlap, Presented);
				for (const FBox& Span : Presented) Previous.Add(Project(Span));
			}
		}
		if (Previous.IsEmpty()) co_return;

		TArray<FBox> Presented;
		co_await GatherPresentedCoarseSpansSteps(*Snapshot, Rect, Presented);
		TArray<FVoxelCoverageRegion> Replacements;
		for (const FBox& Span : Presented) Replacements.Add(Project(Span));
		FVoxelCoverageEvaluationTask Missing;
		FString Error;
		verify(Missing.Begin(Previous, Replacements, Error));
		while (Missing.Advance(64) == EVoxelCoverageEvaluation::Pending) co_await FVoxelGameThreadContinuation::Yield();
		if (Missing.GetState() == EVoxelCoverageEvaluation::Covered) co_return;
		TArray<FVoxelCoverageRegion> Proposed;
		for (const FBox& Cut : Exclusions) Proposed.Add(Project(Cut));
		FVoxelCoverageEvaluationTask Allowed;
		verify(Allowed.Begin(Proposed, Missing.GetUncovered(), Error));
		while (Allowed.Advance(64) == EVoxelCoverageEvaluation::Pending) co_await FVoxelGameThreadContinuation::Yield();
		Exclusions.Reset();
		for (const FVoxelCoverageRegion& Cut : Allowed.GetUncovered())
			Exclusions.Emplace(FVector(Cut.Min.X, Cut.Min.Y, -1.e12), FVector(Cut.Max.X, Cut.Max.Y, 1.e12));
	};
	const auto RetiringCoverage = [&](const FVoxelTerrainSpatialKey Spatial, const FVoxelCoverageRect& Rect,
		TArray<FBox>& Spans, bool& bHidden) -> FVoxelGameThreadContinuation
	{
		const auto Snapshot = Publisher->GetTerrainRenderer().CapturePresentedSnapshot();
		if (!Snapshot || Snapshot->GetWorldEpoch() != WorldEpoch) co_return;
		bool bIntersectsFineWindow = false;
		for (const auto& Pair : GetViewInterest().Sources)
		{
			const auto& View = Pair.Value;
			if (!View.Source.Has(EVoxelStreamingCapability::FineVisual)) continue;
			const auto Intersects = [&Rect](const auto& Bounds)
			{
				return Bounds.Min.X < Rect.Max.X && Bounds.Max.X > Rect.Min.X &&
					Bounds.Min.Y < Rect.Max.Y && Bounds.Max.Y > Rect.Min.Y;
			};
			if ((View.GetCurrentWindow().Serial && Intersects(View.GetCurrentWindow().Bounds)) ||
				(View.GetPendingWindow().IsSet() && Intersects(View.GetPendingWindow()->Bounds)))
			{
				bIntersectsFineWindow = true;
				break;
			}
		}
		// 圆外的列无需等待替代页；圈内仍由已呈现的覆盖接手。
		if (!bIntersectsFineWindow)
		{
			if (VoxelCoarseFootprint::Classify(Spatial, AllDisks) == VoxelCoarseFootprint::EOwnership::Outside)
			{
				bHidden = true;
				co_return;
			}
			VoxelCoarseFootprint::Append(Spatial, AllDisks, false, Spans);
		}
		co_await GatherPresentedCoarseSpansSteps(*Snapshot, Rect, Spans);
		TArray<FVoxelCoverageRect> Projected;
		Projected.Reserve(Spans.Num());
		for (const FBox& Span : Spans)
			Projected.Add({{int32(Span.Min.X), int32(Span.Min.Y)}, {int32(Span.Max.X), int32(Span.Max.Y)}});
		co_await VoxelCoverage::IsFullyCovered2DSteps(Rect, Projected, bHidden);
	};
	for (const FVoxelSurfaceTileKey& LocalKey : LocalSurfaceKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		const TPair<FVoxelSurfaceTileKey, FVoxelViewSourceId> Pair(LocalKey, SurfaceSources.FindRef(LocalKey));
		if (!Pair.Value)
			continue;
		if (!CoverageAffects(SurfaceCoverageRect(Pair.Key)))
			continue;
		const FVoxelPublishGroupKey GroupKey{2, Pair.Key.Coordinate, Pair.Key.Level};
		const FVoxelViewSourceId Water = WaterSources.FindRef(Pair.Key);
		const bool bOwnerWanted = IsRetirementWanted(GroupKey);
		const auto SourceDisposition = Publisher->ClassifyCoverageSource(Pair.Value, bOwnerWanted);
		const auto WaterDisposition = Water ? Publisher->ClassifyCoverageSource(Water, bOwnerWanted) : EVoxelCoverageSourceDisposition::Include;
		if (SourceDisposition == EVoxelCoverageSourceDisposition::WaitForPresentation ||
			WaterDisposition == EVoxelCoverageSourceDisposition::WaitForPresentation)
		{
			MarkPublishGroupCoverageDirty(GroupKey);
			continue;
		}
		const bool bDiscardSource = SourceDisposition == EVoxelCoverageSourceDisposition::SuppressUnpresented;
		const bool bDiscardWater = WaterDisposition == EVoxelCoverageSourceDisposition::SuppressUnpresented;
		const FGuid Group = BeginPublishGroup(GroupKey);
		if (bDiscardSource && (!Water || bDiscardWater))
		{
			Publisher->SetHidden(Group, Pair.Value, true);
			if (Water) Publisher->SetHidden(Group, Water, true);
			continue;
		}
		const bool bWanted = GetInputRoot().SurfaceWanted.Contains(Pair.Key);
		const FVoxelCoverageRect SourceRect = SurfaceCoverageRect(Pair.Key);
		const FVoxelTerrainSpatialKey Spatial{EVoxelTerrainRepresentation::Surface, {Pair.Key.Coordinate.X, Pair.Key.Coordinate.Y, 0}, Pair.Key.Level};
		bool bHidden = false;
		TArray<FBox> Exclusions;
		if (bWanted)
			co_await WantedExclusions(Spatial, Pair.Value, SourceRect, Exclusions);
		else
			co_await RetiringCoverage(Spatial, SourceRect, Exclusions, bHidden);
		if (!bHidden)
		{
			if (SourceDisposition == EVoxelCoverageSourceDisposition::Include && !Publisher->IsCommitted(Pair.Value))
				RecheckCoverageRects.Add(SourceRect);
			if (SourceDisposition == EVoxelCoverageSourceDisposition::Include)
				co_await UpdatePublicationCoverageSteps(Group, Pair.Value, Exclusions, nullptr, !bOwnerWanted);
			if (Water && WaterDisposition == EVoxelCoverageSourceDisposition::Include)
				co_await UpdatePublicationCoverageSteps(Group, Water, MoveTemp(Exclusions), nullptr, !bOwnerWanted);
		}
		if (bHidden || SourceDisposition != EVoxelCoverageSourceDisposition::PreserveWithoutUpdate)
			Publisher->SetHidden(Group, Pair.Value, bHidden || bDiscardSource);
		if (Water && (bHidden || WaterDisposition != EVoxelCoverageSourceDisposition::PreserveWithoutUpdate))
			Publisher->SetHidden(Group, Water, bHidden || bDiscardWater);
	}
	for (const FVoxelMacroTileKey& LocalKey : LocalMacroKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		const TPair<FVoxelMacroTileKey, FVoxelViewSourceId> Pair(LocalKey, MacroSources.FindRef(LocalKey));
		if (!Pair.Value)
			continue;
		if (!CoverageAffects(MacroCoverageRect(Pair.Key)))
			continue;
		const FVoxelPublishGroupKey GroupKey{3, Pair.Key.Coordinate, Pair.Key.Level};
		const bool bOwnerWanted = IsRetirementWanted(GroupKey);
		const auto Disposition = Publisher->ClassifyCoverageSource(Pair.Value, bOwnerWanted);
		if (Disposition == EVoxelCoverageSourceDisposition::WaitForPresentation)
		{
			MarkPublishGroupCoverageDirty(GroupKey);
			continue;
		}
		const FGuid Group = BeginPublishGroup(GroupKey);
		if (Disposition == EVoxelCoverageSourceDisposition::SuppressUnpresented)
		{
			Publisher->SetHidden(Group, Pair.Value, true);
			continue;
		}
		const bool bWanted = GetInputRoot().MacroWanted.Contains(Pair.Key);
		const FVoxelCoverageRect SourceRect = MacroCoverageRect(Pair.Key);
		const FVoxelTerrainSpatialKey Spatial{EVoxelTerrainRepresentation::Macro, {Pair.Key.Coordinate.X, Pair.Key.Coordinate.Y, 0}, Pair.Key.Level};
		bool bHidden = false;
		TArray<FBox> Exclusions;
		if (bWanted)
			co_await WantedExclusions(Spatial, Pair.Value, SourceRect, Exclusions);
		else
			co_await RetiringCoverage(Spatial, SourceRect, Exclusions, bHidden);
		if (!bHidden && Disposition == EVoxelCoverageSourceDisposition::Include)
		{
			if (!Publisher->IsCommitted(Pair.Value))
				RecheckCoverageRects.Add(SourceRect);
			co_await UpdatePublicationCoverageSteps(Group, Pair.Value, MoveTemp(Exclusions), nullptr, !bOwnerWanted);
		}
		if (bHidden || Disposition != EVoxelCoverageSourceDisposition::PreserveWithoutUpdate)
			Publisher->SetHidden(Group, Pair.Value, bHidden);
	}
}

FVoxelGameThreadContinuation FVoxelViewManager::UpdatePublicationCoverageSteps(const FGuid& InGroup,
	FVoxelViewSourceId InSource, TArray<FBox> InBoxes, TSharedPtr<const TArray<FBox>, ESPMode::ThreadSafe> InCommon,
	const bool bInRetainPresented)
{
	bool bSuccess = false;
	Publisher->SetOwnershipChanged(InGroup, false, GetInputRoot().bInitialLayout);
	// 变化范围用于筛选区块。每个受影响区块以完整遮罩替换上一轮结果。
	if (bInRetainPresented)
		co_await Publisher->SetRetainedCoverageSteps(InGroup, InSource, MoveTemp(InBoxes), MoveTemp(InCommon), bSuccess);
	else
		co_await Publisher->SetCoverageSteps(InGroup, InSource, MoveTemp(InBoxes), MoveTemp(InCommon), bSuccess);
	if (!bSuccess) MarkPublishGroupCoverageDirty(InGroup);
}
