#include "Voxel/Rendering/VoxelViewManager.h"

#include "Misc/ScopeExit.h"
#include "HAL/IConsoleManager.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Rendering/VoxelMeshClipper.h"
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
	const auto PresentedFine = CapturePresentedSnapshot();
	FPublicationSources Sources;
	Sources.bScoped = !GetInputRoot().bInitialLayout && !bActiveCoverageFull;
	auto& TargetTerrainNodes = InLayout.TargetTerrainNodes;
	auto& LocalFineKeys = InLayout.LocalFineKeys;
	const bool bInitialLayout = GetInputRoot().bInitialLayout;

#if !UE_BUILD_SHIPPING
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
	auto& FineBoxes = Sources.FineBoxes;
	auto& CommonHeightfieldBoxes = Sources.HeightfieldBoxes;
	auto Box = [](const FVoxelCoverageBox& Bounds)
	{
		return FBox(FVector(Bounds.Min), FVector(Bounds.Max));
	};
	auto Column = [](const FVoxelCoverageRect& Bounds)
	{
		return FBox(FVector(Bounds.Min.X, Bounds.Min.Y, -1.e12), FVector(Bounds.Max.X, Bounds.Max.Y, 1.e12));
	};
	for (const auto& Rect : ActiveDirtyCoverageRects)
		Sources.ScopeBoxes.Add(Column(Rect));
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
	const double NormalizeStarted = FPlatformTime::Seconds();
	if (!bInitialLayout)
	{
		const auto DynamicFine = MakeShared<TArray<FBox>, ESPMode::ThreadSafe>();
		for (const FIntVector& Key : LocalFineKeys)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			if (GetInputRoot().FineWanted.Contains(Key) && IsFineCoverageReady(Key, PresentedFine.Get()))
				DynamicFine->Add(Box(FineCoverageBox(Key)));
		}
		co_await VoxelMeshClipper::NormalizeBoxesSteps(*DynamicFine);
		FineBoxes = CommonHeightfieldBoxes = DynamicFine;
	}
	const double NormalizeMilliseconds = (FPlatformTime::Seconds() - NormalizeStarted) * 1000.0;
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
		[this, Incarnation = TaskOwnerIncarnation, Generated = MoveTemp(GeneratedForCommit)](TConstArrayView<FVoxelPublishGroupKey> Keys)
	{
		if (Incarnation != TaskOwnerIncarnation) return;
		bTerrainBuildStageDirty = true;
		for (const FVoxelPublishGroupKey& Key : Keys)
		{
			if (Key.Representation >= 2 && Key.Representation <= 3)
			{
				const FVoxelTerrainSpatialKey Spatial{static_cast<EVoxelTerrainRepresentation>(Key.Representation + 1), Key.Coordinate, Key.Level};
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
			Publisher->SetValidation(Pair.Value,
				[this, Epoch, ContentSnapshot, DependencyBounds, GuardBounds, FrozenCoverage, bInitialLayout, InitialPartition]
				{
					const bool bPartitionCurrent = bInitialLayout ? InitialPartition.IsValid() && AppliedInputRoot == InitialPartition.Pin() :
						!GuardBounds.IsValid() || CoverageIndex.IsRangeCurrent(FrozenCoverage, GuardBounds.Min, GuardBounds.Max);
					return Epoch == WorldEpoch && bPartitionCurrent && (!DependencyBounds.IsValid() ||
						Module.GetRuntime()->GetChangeHierarchy().IsVersionSnapshotCurrent(ContentSnapshot, DependencyBounds));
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
		UE_LOG(LogTemp, Display, TEXT("Voxel layout masks elapsed ms: masks=%.3f fine=%d heightfield=%d initialLayout=%d fullMaskInputs=%d"),
			NormalizeMilliseconds,
			FineBoxes ? FineBoxes->Num() : 0, CommonHeightfieldBoxes ? CommonHeightfieldBoxes->Num() : 0,
			bInitialLayout, bActiveCoverageFull || bInitialLayout);
		NextTimingLog = Now + 5.0;
	}
}

FVoxelGameThreadContinuation FVoxelViewManager::PublishDynamicSourcesSteps(FPublicationLayout& InLayout, FPublicationSources& InSources)
{
	check(!GetInputRoot().bInitialLayout);
	const auto& LocalSurfaceKeys = InLayout.LocalSurfaceKeys;
	const auto& LocalMacroKeys = InLayout.LocalMacroKeys;
	auto& RecheckCoverageRects = InSources.RecheckCoverageRects;
	const auto CommonHeightfieldBoxes = InSources.HeightfieldBoxes;
	const auto& CoverageSnapshot = InLayout.CoverageSnapshot;
	const auto Column = [](const FVoxelCoverageRect& Bounds) { return FBox(FVector(Bounds.Min.X, Bounds.Min.Y, -1.e12), FVector(Bounds.Max.X, Bounds.Max.Y, 1.e12)); };

	const auto& SurfaceExclusionKeys = LocalSurfaceKeys;
	const auto& MacroExclusionKeys = LocalMacroKeys;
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
		bool bHidden = false;
		if (!bWanted)
			co_await VoxelCoverage::IsFullyCovered2DSteps(SurfaceCoverageRect(Pair.Key), CoverageSnapshot.Macro, bHidden);
		const FVoxelCoverageRect SourceRect = SurfaceCoverageRect(Pair.Key);
		if (!CoverageAffects(SourceRect))
		{
			Publisher->SetHidden(Group, Pair.Value, bHidden || bDiscardSource);
			if (Water) Publisher->SetHidden(Group, Water, bHidden || bDiscardWater);
			continue;
		}
		TArray<FBox> Exclusions;
		for (const FVoxelSurfaceTileKey& Key : SurfaceExclusionKeys)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			if (SurfaceReady.Contains(Key) &&
				GetInputRoot().SurfaceWanted.Contains(Key) && Key != Pair.Key &&
				(!bWanted || Key.Level < Pair.Key.Level))
				if (SourceRect.Intersects(SurfaceCoverageRect(Key)))
					Exclusions.Add(Column(SurfaceCoverageRect(Key)));
		}
		if (!bWanted)
		{
			for (const FVoxelMacroTileKey& Key : LocalMacroKeys)
			{
				co_await FVoxelGameThreadContinuation::Yield();
				if (MacroReady.Contains(Key) && GetInputRoot().MacroWanted.Contains(Key))
					if (SourceRect.Intersects(MacroCoverageRect(Key)))
						Exclusions.Add(Column(MacroCoverageRect(Key)));
			}
		}
		if (!bHidden)
		{
			if (SourceDisposition == EVoxelCoverageSourceDisposition::Include && !Publisher->IsCommitted(Pair.Value))
				RecheckCoverageRects.Add(SourceRect);
			if (SourceDisposition == EVoxelCoverageSourceDisposition::Include)
				co_await UpdatePublicationCoverageSteps(InSources, Group, Pair.Value, Exclusions, CommonHeightfieldBoxes, !bOwnerWanted, false);
			if (Water && WaterDisposition == EVoxelCoverageSourceDisposition::Include)
				co_await UpdatePublicationCoverageSteps(InSources, Group, Water, MoveTemp(Exclusions), CommonHeightfieldBoxes, !bOwnerWanted, false);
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
		bool bHidden = false;
		if (!bWanted)
			co_await VoxelCoverage::IsFullyCovered2DSteps(MacroCoverageRect(Pair.Key), CoverageSnapshot.Surface, bHidden);
		const FVoxelCoverageRect SourceRect = MacroCoverageRect(Pair.Key);
		if (!CoverageAffects(SourceRect))
		{
			Publisher->SetHidden(Group, Pair.Value, bHidden);
			continue;
		}
		TArray<FBox> Exclusions;
		for (const FVoxelSurfaceTileKey& Key : SurfaceExclusionKeys)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			if (SurfaceReady.Contains(Key) &&
				GetInputRoot().SurfaceWanted.Contains(Key))
				if (SourceRect.Intersects(SurfaceCoverageRect(Key)))
					Exclusions.Add(Column(SurfaceCoverageRect(Key)));
		}
		for (const FVoxelMacroTileKey& Key : MacroExclusionKeys)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			if (MacroReady.Contains(Key) &&
				GetInputRoot().MacroWanted.Contains(Key) && Key != Pair.Key &&
				(!bWanted || Key.Level < Pair.Key.Level))
				if (SourceRect.Intersects(MacroCoverageRect(Key)))
					Exclusions.Add(Column(MacroCoverageRect(Key)));
		}
		if (!bHidden && Disposition == EVoxelCoverageSourceDisposition::Include)
		{
			if (!Publisher->IsCommitted(Pair.Value))
				RecheckCoverageRects.Add(SourceRect);
			co_await UpdatePublicationCoverageSteps(InSources, Group, Pair.Value, MoveTemp(Exclusions), CommonHeightfieldBoxes, !bOwnerWanted, false);
		}
		if (bHidden || Disposition != EVoxelCoverageSourceDisposition::PreserveWithoutUpdate)
			Publisher->SetHidden(Group, Pair.Value, bHidden);
	}
}

FVoxelGameThreadContinuation FVoxelViewManager::UpdatePublicationCoverageSteps(const FPublicationSources& InSources, const FGuid& InGroup,
	FVoxelViewSourceId InSource, TArray<FBox> InBoxes, TSharedPtr<const TArray<FBox>, ESPMode::ThreadSafe> InCommon,
	const bool bInRetainPresented, const bool bInKeepRetainedLocal)
{
	bool bSuccess = false;
	if (InSources.bScoped)
		co_await Publisher->SetScopedCoverageSteps(InGroup, InSource, MoveTemp(InBoxes), MoveTemp(InCommon), InSources.ScopeBoxes, bSuccess, bInRetainPresented);
	else if (bInRetainPresented && bInKeepRetainedLocal)
		co_await Publisher->SetSharedCoverageSteps(InGroup, InSource, MoveTemp(InCommon), bSuccess);
	else if (bInRetainPresented)
		co_await Publisher->SetRetainedCoverageSteps(InGroup, InSource, MoveTemp(InBoxes), MoveTemp(InCommon), bSuccess);
	else
		co_await Publisher->SetCoverageSteps(InGroup, InSource, MoveTemp(InBoxes), MoveTemp(InCommon), bSuccess);
	if (!bSuccess) MarkPublishGroupCoverageDirty(InGroup);
}
