#include "Voxel/Rendering/VoxelViewManager.h"

#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Rendering/VoxelCoverage.h"
#include "Voxel/Rendering/VoxelMeshClipper.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/VoxelModule.h"

void FVoxelViewManager::AdvanceInitialLayout(const double InDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewInitialLayout);
	if (FPlatformTime::Seconds() >= InDeadline) return;
	if (!InitialLayoutContinuation.IsValid())
	{
		bInitialLayoutDirty = false;
		bActiveCoverageFull = true;
		ActiveDirtyCoverageRects.Reset();
		CoverageInterestSnapshot = AppliedInterestSnapshot;
		CoverageInputRoot = AppliedInputRoot;
		ActiveCoveragePublishGroups = MoveTemp(OpenPublishGroups);
		InitialLayoutContinuation = ResolveInitialLayoutSteps();
	}
	{
		TGuardValue<bool> ReadScope(bCoverageReadScope, true);
		while (!InitialLayoutContinuation.IsComplete() && FPlatformTime::Seconds() < InDeadline)
			InitialLayoutContinuation.Resume();
	}
	if (!InitialLayoutContinuation.IsComplete()) return;
	InitialLayoutContinuation.Reset();
	CoverageInterestSnapshot.Reset();
	ReleaseInputRoot(CoverageInputRoot);
	for (const auto& Rect : FailedPublishCoverageRects) MarkCoverageDirty(Rect);
	FailedPublishCoverageRects.Reset();
}

bool FVoxelViewManager::NeedsInitialPublication(const FVoxelPublishGroupKey& InKey, const FVoxelViewSourceId InSource, const bool bInVisible) const
{
	if (ActiveCoveragePublishGroups.Contains(InKey)) return true;
	return InSource && !Publisher->IsGroupBusy(InKey) &&
		(!Publisher->IsCommitted(InSource) || Publisher->IsHidden(InSource) == bInVisible);
}

FVoxelGameThreadContinuation FVoxelViewManager::PublishInitialSourcesSteps(FPublicationLayout& InLayout, FPublicationSources& InSources)
{
	check(GetInputRoot().bInitialLayout);
	const auto& Initial = GetInputRoot();
	const auto GetInitialFineExclusions = [&](const FVoxelCoverageRect& Rect)
	{
		TSharedPtr<TArray<FBox>, ESPMode::ThreadSafe> Boxes;
		for (const FBox& Near : Initial.InitialFineExclusions)
		{
			if (Near.Min.X < Rect.Max.X && Near.Max.X > Rect.Min.X &&
				Near.Min.Y < Rect.Max.Y && Near.Max.Y > Rect.Min.Y)
			{
				if (!Boxes) Boxes = MakeShared<TArray<FBox>, ESPMode::ThreadSafe>();
				Boxes->Add(Near);
			}
		}
		return Boxes;
	};
	for (const auto& Key : InLayout.LocalSurfaceKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		const auto Source = SurfaceSources.FindRef(Key);
		const auto Water = WaterSources.FindRef(Key);
		const FVoxelPublishGroupKey GroupKey{2, Key.Coordinate, Key.Level};
		if (!Source || (!NeedsInitialPublication(GroupKey, Source, true) &&
			(!Water || !NeedsInitialPublication(GroupKey, Water, true)))) continue;
		const auto Group = BeginPublishGroup(GroupKey);
		const auto Rect = SurfaceCoverageRect(Key);
		if (!Publisher->IsCommitted(Source)) InSources.RecheckCoverageRects.Add(Rect);
		const FVoxelTerrainSpatialKey Spatial{EVoxelTerrainRepresentation::Surface, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level};
		auto Exclusions = Initial.InitialCoarseExclusions.FindRef(Spatial);
		const auto Near = GetInitialFineExclusions(Rect);
		co_await UpdatePublicationCoverageSteps(InSources, Group, Source, Exclusions, Near);
		if (Water) co_await UpdatePublicationCoverageSteps(InSources, Group, Water, MoveTemp(Exclusions), Near);
		Publisher->SetHidden(Group, Source, false);
		if (Water) Publisher->SetHidden(Group, Water, false);
	}
	for (const auto& Key : InLayout.LocalMacroKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		const auto Source = MacroSources.FindRef(Key);
		const FVoxelPublishGroupKey GroupKey{3, Key.Coordinate, Key.Level};
		if (!Source || !NeedsInitialPublication(GroupKey, Source, true)) continue;
		const auto Group = BeginPublishGroup(GroupKey);
		const auto Rect = MacroCoverageRect(Key);
		if (!Publisher->IsCommitted(Source)) InSources.RecheckCoverageRects.Add(Rect);
		const FVoxelTerrainSpatialKey Spatial{EVoxelTerrainRepresentation::Macro, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level};
		co_await UpdatePublicationCoverageSteps(InSources, Group, Source,
			Initial.InitialCoarseExclusions.FindRef(Spatial), GetInitialFineExclusions(Rect));
		Publisher->SetHidden(Group, Source, false);
	}
}

FVoxelGameThreadContinuation FVoxelViewManager::ResolveInitialLayoutSteps()
{
	check(GetInputRoot().bInitialLayout);
	bCoverageRetryRequested = false;
	ON_SCOPE_EXIT
	{
		if (bCoverageRetryRequested)
		{
			// 失败发生在提交之前；归还原分组，下一轮按最新输入重新计算覆盖。
			RestorePublicationGroups();
			bHeightfieldTopologyDirty = true;
		}
	};
	FPublicationLayout Layout;
	Layout.PlanningStartedSeconds = FPlatformTime::Seconds();
	bool bCaptured = false;
	co_await CaptureCoverageCandidateSteps(Layout.LocalFineKeys, Layout.LocalSurfaceKeys, Layout.LocalMacroKeys, Layout.CandidateLease, bCaptured);
	if (!bCaptured) { RetryActiveCoverage(); co_return; }
	if (bCoverageRetryRequested) co_return;
	co_await PublishTerrainLayoutSteps(MoveTemp(Layout));
}
