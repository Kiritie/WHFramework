#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Main/MainModule.h"
#include "Voxel/Rendering/VoxelViewManager.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#include "Voxel/Rendering/VoxelSurfaceProxy.h"
#include "Voxel/VoxelModule.h"
#include "Voxel/Streaming/VoxelInterestRuntime.h"
#include "Voxel/Streaming/VoxelInterestManager.h"
#include "Voxel/Tests/VoxelTestUtilities.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/Generation/VoxelManifestCodec.h"
#include "Voxel/Serialization/VoxelBinaryCodec.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelManagerLocalCoverageTest,
	"WHFramework.Voxel.Rendering.ManagerLocalCoverage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelManagerLocalCoverageTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	UVoxelModule* Module = NewObject<UVoxelModule>();
	FString FixtureError;
	if (!Module->Registry.Build({}, false, FixtureError)) return false;
	const auto Shapes = MakeShared<FVoxelShapeRegistry, ESPMode::ThreadSafe>();
	Shapes->BuildDefaults();
	Module->Shapes = Shapes;
	Module->Generator = VoxelTest::MakeGenerator();
	Module->Epoch = 7;
	Module->GenerationConfig = VoxelTest::MakeGenerationConfig();
	Module->Manifest.WorldId = FGuid::NewGuid();
	Module->Manifest.RegistryHash = Module->GetRegistry()->Hash;
	Module->Manifest.RecipeHash = Module->GenerationConfig->Recipe->RecipeHash;
	Module->Manifest.Settings = Module->GenerationConfig->Recipe->Settings;
	Module->Manifest.BaseSampleHash = VoxelBinary::Mix64(FVoxelManifestCodec::RecipeFingerprint(Module->Manifest) ^
		VoxelBinary::Mix64(Module->Manifest.RegistryHash) ^ VoxelBinary::Mix64(Module->Manifest.RecipeHash));
	const auto CreateScheduler = [this](const uint64 Epoch, TUniquePtr<FVoxelTaskScheduler>& OutScheduler)
	{
		const auto Control = FVoxelGenerationConsumerKey::Section(Epoch, FGuid::NewGuid(), 1, {}, 1);
		TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> GeometryResources, FactResources;
		FString Error;
		return TestTrue(TEXT("Coverage fixture admits its original ledgers and scheduler identity"),
			FVoxelTerrainResources::Create({}, Control, GeometryResources, Error) &&
			FVoxelTerrainResources::Create({}, Control, FactResources, Error) &&
			FVoxelTaskScheduler::Create(GeometryResources.ToSharedRef(), FactResources.ToSharedRef(), Control, OutScheduler, Error) &&
			OutScheduler->InitializeStatistics(Epoch));
	};
	TUniquePtr<FVoxelTaskScheduler> SchedulerOwner;
	if (!CreateScheduler(7, SchedulerOwner)) return false;
	auto& Scheduler = *SchedulerOwner;
	FVoxelViewManager Manager(*Module, Scheduler, 7);
	Scheduler.StopAndJoin();
	const FVoxelPublishGroupKey ColumnOwner{0, FIntPoint(-7, 5), 0};
	const FVoxelPublishGroupKey DistantOwner{0, FIntPoint(1000, 5), 0};
	const FVoxelViewKey Original{FIntVector(-7, 5, 0), 0};
	const FVoxelViewKey Intermediate{FIntVector(-7, 5, 1), 0};
	const FVoxelViewKey Latest{FIntVector(-7, 5, 2), 0};
	const FVoxelViewKey DistantNode{FIntVector(1000, 5, 0), 0};
	const TArray<FVoxelViewKey> OlderSnapshot{Intermediate}, NewerSnapshot{Latest};
	Manager.CommitTerrainOwnership(ColumnOwner, MakeArrayView(&Original, 1));
	Manager.CommitTerrainOwnership(DistantOwner, MakeArrayView(&DistantNode, 1));
	Manager.CommitTerrainOwnership(ColumnOwner, OlderSnapshot);
	Manager.CommitTerrainOwnership(ColumnOwner, NewerSnapshot);
	TestTrue(TEXT("A later immutable ownership snapshot replaces nodes committed by its predecessor"),
		Manager.VisibleTerrainNodes.Contains(Latest) && !Manager.VisibleTerrainNodes.Contains(Original) &&
		!Manager.VisibleTerrainNodes.Contains(Intermediate));
	TestTrue(TEXT("Replacing a column preserves an independent distant owner"), Manager.VisibleTerrainNodes.Contains(DistantNode));
	Manager.CommitTerrainOwnership(ColumnOwner, {});
	TestFalse(TEXT("An empty owner target retires its latest committed vertical nodes"), Manager.VisibleTerrainNodes.Contains(Latest));
	TestFalse(TEXT("An empty target releases its derived owner lookup"), Manager.VisibleTerrainNodesByGroup.Contains(ColumnOwner));
	Manager.Reset();
	TestTrue(TEXT("Reset releases both committed nodes and their owner index"),
		Manager.VisibleTerrainNodes.IsEmpty() && Manager.VisibleTerrainNodesByGroup.IsEmpty());
	const auto SameRect = [](const FVoxelCoverageRect& Left, const FVoxelCoverageRect& Right)
	{
		return Left.Min == Right.Min && Left.Max == Right.Max;
	};
	const FVoxelCoverageRect First{{0, 0}, {10, 10}};
	const FVoxelCoverageRect Second{{100, 0}, {110, 10}};
	const FVoxelCoverageRect Third{{200, 0}, {210, 10}};
	TArray<FVoxelCoverageRect> Pending{First, Second, Third};
	for (int32 Update = 0; Update < 8; ++Update)
	{
		FVoxelViewManager::MergeCoverageRect(Pending, First);
	}
	TestTrue(TEXT("Repeated updates retain the oldest overlapping scope before independent scopes"),
		Pending.Num() == 3 && SameRect(Pending[0], {{-1, -1}, {11, 11}}) &&
		SameRect(Pending[1], Second) && SameRect(Pending[2], Third));
	const FVoxelCoverageRect Fourth{{300, 0}, {310, 10}};
	FVoxelViewManager::MergeCoverageRect(Pending, Fourth);
	TestTrue(TEXT("A new independent scope is appended without reordering existing scopes"),
		Pending.Num() == 4 && SameRect(Pending[1], Second) && SameRect(Pending[2], Third) &&
		SameRect(Pending[3], {{299, -1}, {311, 11}}));
	TArray<FVoxelCoverageRect> Bridged{
		{{0, 0}, {10, 10}}, {{100, 100}, {110, 110}}, {{8, 12}, {18, 22}}, {{200, 200}, {210, 210}}};
	FVoxelViewManager::MergeCoverageRect(Bridged, {{16, 0}, {20, 14}});
	TestTrue(TEXT("A later intersection expands backwards to the earliest merged scope"),
		Bridged.Num() == 3 && SameRect(Bridged[0], {{0, -1}, {21, 22}}) &&
		SameRect(Bridged[1], {{100, 100}, {110, 110}}) && SameRect(Bridged[2], {{200, 200}, {210, 210}}));
	TArray<FVoxelCoverageRect> Empty;
	FVoxelViewManager::MergeCoverageRect(Empty, {{-64, -64}, {-48, -48}});
	TestTrue(TEXT("An empty queue keeps the original one-cell halo, including negative coordinates"),
		Empty.Num() == 1 && SameRect(Empty[0], {{-65, -65}, {-47, -47}}));
	TArray<FVoxelCoverageRect> Touching{{{0, 0}, {10, 10}}};
	FVoxelViewManager::MergeCoverageRect(Touching, {{11, 0}, {20, 10}});
	TestEqual(TEXT("Half-open scopes that only touch after the halo stay distinct"), Touching.Num(), 2);
	FVoxelViewManager::MergeCoverageRect(Touching, {{10, 0}, {11, 10}});
	TestTrue(TEXT("A halo intersection merges both adjacent scopes"), Touching.Num() == 1 &&
		SameRect(Touching[0], {{0, -1}, {21, 11}}));
	const auto RectLess = [](const FVoxelCoverageRect& Left, const FVoxelCoverageRect& Right)
	{
		if (Left.Min.X != Right.Min.X) return Left.Min.X < Right.Min.X;
		if (Left.Min.Y != Right.Min.Y) return Left.Min.Y < Right.Min.Y;
		if (Left.Max.X != Right.Max.X) return Left.Max.X < Right.Max.X;
		return Left.Max.Y < Right.Max.Y;
	};
	FRandomStream Random(1975);
	for (int32 Trial = 0; Trial < 128; ++Trial)
	{
		TArray<FVoxelCoverageRect> Actual;
		for (int32 Index = 0; Index < 16; ++Index)
		{
			const FIntPoint Min(Random.RandRange(-64, 64), Random.RandRange(-64, 64));
			Actual.Add({Min, Min + FIntPoint(Random.RandRange(1, 24), Random.RandRange(1, 24))});
		}
		TArray<FVoxelCoverageRect> Reference = Actual;
		const FIntPoint Min(Random.RandRange(-64, 64), Random.RandRange(-64, 64));
		const FVoxelCoverageRect Added{Min, Min + FIntPoint(Random.RandRange(1, 24), Random.RandRange(1, 24))};
		FVoxelCoverageRect OldMerged{Added.Min - FIntPoint(1, 1), Added.Max + FIntPoint(1, 1)};
		for (int32 Index = 0; Index < Reference.Num();)
		{
			const FVoxelCoverageRect& Existing = Reference[Index];
			if (!OldMerged.Intersects(Existing)) { ++Index; continue; }
			OldMerged.Min.X = FMath::Min(OldMerged.Min.X, Existing.Min.X);
			OldMerged.Min.Y = FMath::Min(OldMerged.Min.Y, Existing.Min.Y);
			OldMerged.Max.X = FMath::Max(OldMerged.Max.X, Existing.Max.X);
			OldMerged.Max.Y = FMath::Max(OldMerged.Max.Y, Existing.Max.Y);
			Reference.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			Index = 0;
		}
		Reference.Add(OldMerged);
		FVoxelViewManager::MergeCoverageRect(Actual, Added);
		Reference.Sort(RectLess);
		Actual.Sort(RectLess);
		if (!TestEqual(TEXT("Stable merge preserves the previous coverage rectangle count"), Actual.Num(), Reference.Num())) return false;
		for (int32 Index = 0; Index < Actual.Num(); ++Index)
		{
			if (!TestTrue(TEXT("Stable merge preserves every previous coverage rectangle"), SameRect(Actual[Index], Reference[Index]))) return false;
		}
	}
	Manager.bCoverageDirty = false;
	Manager.bCoverageDirtyFull = false;
	Manager.DirtyCoverageRects = {First};
	Manager.ActiveDirtyCoverageRects = {Second};
	Manager.MarkCoverageDirty({});
	TestTrue(TEXT("Invalid dirty bounds retain the existing full-coverage fallback without altering the active scope"),
		Manager.bCoverageDirty && Manager.bCoverageDirtyFull && Manager.DirtyCoverageRects.IsEmpty() &&
		Manager.ActiveDirtyCoverageRects.Num() == 1 && SameRect(Manager.ActiveDirtyCoverageRects[0], Second));
	Manager.ActiveDirtyCoverageRects.Reset();
	Manager.bCoverageDirty = false;
	Manager.bCoverageDirtyFull = false;
	FVoxelInterestDelta DataOnly;
	DataOnly.AddedExact.Add(FIntVector::ZeroValue);
	Manager.ApplyInterestDelta(DataOnly);
	TestFalse(TEXT("Data or priority revisions do not force visual coverage work"), Manager.bCoverageDirty);
	FVoxelInterestDelta VisualDelta;
	VisualDelta.bVisualPartitionChanged = true;
	VisualDelta.AddedFine.Add(FIntVector(-2, -2, 0));
	VisualDelta.RemovedFine.Add(FIntVector(-2, -2, 1));
	VisualDelta.AddedSurface.Add({FIntPoint(1000, 0), 1});
	VisualDelta.RemovedSurface.Add({FIntPoint(4000, 0), 0});
	VisualDelta.AddedMacro.Add({FIntPoint(100, 0), 0});
	Manager.ApplyInterestDelta(VisualDelta);
	TestTrue(TEXT("A visual delta dirties only its added and removed representation footprints"),
		Manager.bCoverageDirty && !Manager.bCoverageDirtyFull && Manager.DirtyCoverageRects.Num() == 4);
	Manager.bActiveCoverageFull = false;
	Manager.ActiveDirtyCoverageRects = Manager.DirtyCoverageRects;
	TestTrue(TEXT("Negative Fine additions and vertical removals share the same local scope"),
		Manager.CoverageAffects(Manager.FineCoverageRect(FIntVector(-2, -2, 0))));
	TestTrue(TEXT("A removed distant Surface is included in the coverage handoff"),
		Manager.CoverageAffects(Manager.SurfaceCoverageRect({FIntPoint(4000, 0), 0})));
	TestFalse(TEXT("Independent space between sparse changes is not refreshed"),
		Manager.CoverageAffects(Manager.FineCoverageRect(FIntVector(100, 100, 0))));
	Manager.ActiveDirtyCoverageRects = {{FIntPoint::ZeroValue, FIntPoint(16, 16)}};
	Manager.ExpandActiveCoverage(Manager.SurfaceCoverageRect({FIntPoint(1000, 0), 1}));
	TestTrue(TEXT("A discovered distant handoff extends the active scope without a global refresh"),
		!Manager.bActiveCoverageFull && Manager.CoverageAffects(Manager.FineCoverageRect(FIntVector::ZeroValue)) &&
		Manager.CoverageAffects(Manager.SurfaceCoverageRect({FIntPoint(1000, 0), 1})));
	TestFalse(TEXT("Extending a distant handoff preserves unrelated intermediate space"),
		Manager.CoverageAffects(Manager.FineCoverageRect(FIntVector(100, 100, 0))));
	Manager.Reset();
	TUniquePtr<FVoxelTaskScheduler> ScopedSchedulerOwner;
	if (!CreateScheduler(8, ScopedSchedulerOwner)) return false;
	auto& ScopedScheduler = *ScopedSchedulerOwner;
	Module->Epoch = 8;
	Module->Runtime = MakeUnique<FVoxelWorldRuntime>(8, true, Module->GetRegistry().ToSharedRef(),
		Module->Generator.ToSharedRef(), ScopedScheduler.GetRuntimeResources());
	ON_SCOPE_EXIT { ScopedScheduler.StopAndJoin(); Module->Runtime.Reset(); };
	FVoxelViewManager ScopedManager(*Module, ScopedScheduler, 8);
	auto& Interest = const_cast<FVoxelInterestSet&>(Module->GetCurrentInterest());
	const FVoxelViewKey NearRoot{FIntVector::ZeroValue, 1};
	const FVoxelViewKey FarRoot{FIntVector(100, 0, 0), 1};
	TArray<FVoxelViewKey> NearChildren;
	NearRoot.GetChildren(NearChildren);
	for (const auto& Child : NearChildren)
	{
		ScopedManager.FineReady.Add(Child.Coordinate);
		ScopedManager.GetInputRoot().FineWanted.Add(Child.Coordinate);
		const FVoxelFinePageKey Page{Child.Coordinate, 0};
		ScopedManager.GetInputRoot().FinePagePlan.Pages.Add(Page);
		ScopedManager.GetInputRoot().FinePagePlan.SectionOwners.Add(Child.Coordinate, Page);
		ScopedManager.IndexCoverage(Child);
	}
	for (const FVoxelViewKey& Root : {NearRoot, FarRoot})
	{
		auto Record = MakeShared<FVoxelCoverageRecord, ESPMode::ThreadSafe>();
		Record->Geometry = {{EVoxelTerrainRepresentation::Surface, Root.Coordinate, Root.Level}, 2,
			Module->Manifest.Settings.MinZ, Module->Manifest.Settings.MaxZ, Module->Manifest.BaseSampleHash, Module->GetRegistry()->Hash};
		Interest.Geometry.Add(Record->Geometry.Key, Record->Geometry);
		const auto Bounds = Root.GetBounds(); Record->Min = Bounds.Min; Record->Max = Bounds.Max;
	}
	ScopedManager.CommitTerrainOwnership({1, FIntPoint(NearRoot.Coordinate.X, NearRoot.Coordinate.Y), NearRoot.Level}, MakeArrayView(&NearRoot, 1));
	ScopedManager.CommitTerrainOwnership({1, FIntPoint(FarRoot.Coordinate.X, FarRoot.Coordinate.Y), FarRoot.Level}, MakeArrayView(&FarRoot, 1));
	ScopedManager.bActiveCoverageFull = false;
	ScopedManager.ActiveDirtyCoverageRects = {{FIntPoint::ZeroValue, FIntPoint(16, 16)}};
	ScopedManager.ResolveCoverageVisibility();
	ScopedManager.Publisher->Tick();
	TestTrue(TEXT("Prepared children retain the coarse parent until their Native Atom receipts"), ScopedManager.VisibleTerrainNodes.Contains(NearRoot));
	for (const auto& Child : NearChildren)
		TestFalse(TEXT("A dirty root cannot publish a prepared child without a Native Atom receipt"), ScopedManager.VisibleTerrainNodes.Contains(Child));
	TestTrue(TEXT("A distant unready root retains its previous committed ownership"), ScopedManager.VisibleTerrainNodes.Contains(FarRoot));
	UWorld* FixtureWorld = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(FixtureWorld);
	const FVoxelSurfaceTileKey SurfaceKey{FIntPoint::ZeroValue, 2};
	auto Surface = MakeShared<FVoxelSurfaceTileData, ESPMode::ThreadSafe>();
	Surface->Key = SurfaceKey;
	Surface->Geometry = {{EVoxelTerrainRepresentation::Surface, FIntVector(SurfaceKey.Coordinate.X, SurfaceKey.Coordinate.Y, 0), SurfaceKey.Level}, 2, -128, 256, 17, 23};
	Surface->Side = 33;
	Surface->Step = 2;
	Surface->Revision = 1;
	Surface->GroundZ.Init(32, Surface->GetVertexCount());
	Surface->WaterZ.Init(MIN_int32, Surface->GetVertexCount());
	Surface->SurfaceStates.Init(FVoxelBlockState(0, 0), Surface->GetVertexCount());
	Surface->Flags.Init(0, Surface->GetVertexCount());
	ScopedManager.SurfaceData.Add(SurfaceKey, Surface);
	ScopedManager.SurfaceRevisions.Add(SurfaceKey, 1);
	ScopedManager.bHeightfieldTopologyDirty = true;
	ScopedManager.SurfaceReady.Add(SurfaceKey);
	ScopedManager.GetInputRoot().SurfaceWanted.Add(SurfaceKey);
	ScopedManager.SurfaceSources.Add(SurfaceKey, FVoxelViewSourceId::NewId());
	Interest.Geometry.Add(Surface->Geometry.Key, Surface->Geometry);
	ScopedManager.IndexCoverage(SurfaceKey);
	ScopedManager.VisibleTerrainNodes.Reset();
	ScopedManager.VisibleTerrainNodesByGroup.Reset();
	ScopedManager.CommitTerrainOwnership({1, FIntPoint(NearRoot.Coordinate.X, NearRoot.Coordinate.Y), NearRoot.Level}, MakeArrayView(&NearRoot, 1));
	ScopedManager.CommitTerrainOwnership({1, FIntPoint(FarRoot.Coordinate.X, FarRoot.Coordinate.Y), FarRoot.Level}, MakeArrayView(&FarRoot, 1));
	ScopedManager.bActiveCoverageFull = false;
	ScopedManager.ActiveDirtyCoverageRects = {{FIntPoint::ZeroValue, FIntPoint(16, 16)}};
	ScopedManager.ResolveCoverageVisibility();
	ScopedManager.Publisher->Tick();
	ScopedScheduler.StopAndJoin();
	ScopedManager.Reset();
	FixtureWorld->DestroyWorld(false);
	GEngine->DestroyWorldContext(FixtureWorld);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelInterestInputBudgetTest,
	"WHFramework.Voxel.Rendering.InterestInputBudget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelInterestInputBudgetTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Interest budget fixture has a World"), World)) return false;
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	AMainModule* Owner = World->SpawnActor<AMainModule>();
	if (!TestNotNull(TEXT("Interest budget fixture has its module owner"), Owner)) return false;
	UVoxelModule* Module = NewObject<UVoxelModule>(Owner);
	if (!TestEqual(TEXT("Fine admissions resolve the actual authority World"), Module->GetWorld(), World)) return false;
	Module->Epoch = 9;
	FString FixtureError;
	if (!Module->Registry.Build({}, false, FixtureError)) return false;
	const auto Shapes = MakeShared<FVoxelShapeRegistry, ESPMode::ThreadSafe>();
	Shapes->BuildDefaults();
	Module->Shapes = Shapes;
	Module->Generator = VoxelTest::MakeGenerator();
	const auto Control = FVoxelGenerationConsumerKey::Section(9, FGuid::NewGuid(), 1, {}, 1);
	Module->GenerationConfig = VoxelTest::MakeGenerationConfig();
	Module->Manifest.WorldId = FGuid::NewGuid();
	Module->Manifest.RegistryHash = Module->GetRegistry()->Hash;
	Module->Manifest.RecipeHash = Module->GenerationConfig->Recipe->RecipeHash;
	Module->Manifest.Settings = Module->GenerationConfig->Recipe->Settings;
	Module->Manifest.BaseSampleHash = VoxelBinary::Mix64(FVoxelManifestCodec::RecipeFingerprint(Module->Manifest) ^
		VoxelBinary::Mix64(Module->Manifest.RegistryHash) ^ VoxelBinary::Mix64(Module->Manifest.RecipeHash));
	if (!TestTrue(TEXT("Fine admission fixture has its actual generation identity"), Module->Manifest.BaseSampleHash != 0)) return false;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> GeometryResources, FactResources;
	if (!TestTrue(TEXT("Fine budget fixture admits original geometry and fact ledgers"),
		FVoxelTerrainResources::Create({}, Control, GeometryResources, FixtureError) &&
		FVoxelTerrainResources::Create({}, Control, FactResources, FixtureError) &&
		FVoxelTaskScheduler::Create(GeometryResources.ToSharedRef(), FactResources.ToSharedRef(), Control, Module->Scheduler, FixtureError))) return false;
	ON_SCOPE_EXIT
	{
		Module->Scheduler->StopAndJoin();
		Module->Runtime.Reset();
		Module->Scheduler.Reset();
	};
	auto& Scheduler = *Module->Scheduler;
	if (!TestTrue(TEXT("Fine budget fixture initializes its original scheduler epoch"), Scheduler.InitializeStatistics(9))) return false;
	Module->Runtime = MakeUnique<FVoxelWorldRuntime>(9, true, Module->Registry.GetSnapshot().ToSharedRef(),
		Module->Generator.ToSharedRef(), FactResources.ToSharedRef());
	Scheduler.BindFrameContext(Module->GetTerrainFrameContext());
	FVoxelViewManager Manager(*Module, Scheduler, 9);
	uint64 FrameSerial = 0;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> QueuedDesired;
	const auto FlushDesired = [&]
	{
		if (QueuedDesired && Module->DesiredInterest == Module->CurrentInterest)
			Module->DesiredInterest = MoveTemp(QueuedDesired);
	};
	const auto QueueDesired = [&](FVoxelInterestSet Value)
	{
		Value.SafetyWorldEpoch = Module->Epoch;
		Value.SafetyRegistryRevision = Module->GetRegistry()->Hash;
		Value.SafetyShapeRevision = Module->Shapes->GetContentHash();
		Value.SafetyVersions = MakeShared<const FVoxelChangeHierarchySnapshot, ESPMode::ThreadSafe>(Module->Runtime->GetChangeHierarchy().CaptureVersionSnapshot());
		for (const auto& Pair : Value.Sources)
		{
			auto& Registered = Module->Sources.FindOrAdd(Pair.Key);
			Registered.Owner = Module;
			Registered.Value = Pair.Value.Source;
		}
		const auto Snapshot = MakeShared<const FVoxelInterestSet, ESPMode::ThreadSafe>(MoveTemp(Value));
		if (Module->DesiredInterest == Module->CurrentInterest) Module->DesiredInterest = Snapshot;
		else QueuedDesired = Snapshot;
	};
	const auto BeginFrame = [&]
	{
		return Module->GetTerrainFrameContext().Begin(9, ++FrameSerial, FPlatformTime::Seconds(), {});
	};
	const auto EndFrame = [&]
	{
		Module->GetTerrainFrameContext().End(FPlatformTime::Seconds());
	};
	const auto TickManager = [&](const uint64 Revision, TConstArrayView<FVector> Observers)
	{
		verify(BeginFrame());
		Manager.Tick(Revision, Observers);
		EndFrame();
		FlushDesired();
	};
	FVoxelStreamingSource Source;
	Source.Id = FGuid::NewGuid();
	TickManager(0, {});
	TestFalse(TEXT("Bootstrap waits for the first accepted publication snapshot"), Manager.PendingInterestSnapshot.IsValid());
	TestFalse(TEXT("Unaccepted bootstrap state is never applied as a complete interest"), Manager.AppliedInterestSnapshot.IsValid());
	FVoxelInterestSet EmptyInterest;
	EmptyInterest.PublicationRevision = 1;
	Module->CurrentInterest = MakeShared<const FVoxelInterestSet, ESPMode::ThreadSafe>(EmptyInterest);
	Module->DesiredInterest = Module->CurrentInterest;
	Manager.AppliedInterestSnapshot = Module->CurrentInterest;
	Manager.AppliedInterestRevision = 1;
	Manager.QueueRetirement({4, FIntVector(9999), 0});
	int32 Committed = 0;
	const FGuid EmptyGroup = Manager.Publisher->BeginGroup({0, FIntVector(9999), 0});
	Manager.Publisher->SetOwnershipChanged(EmptyGroup, true);
	Manager.Publisher->SetCommitCallbacks({},
		[&Committed](TConstArrayView<FVoxelPublishGroupKey> Keys)
		{
			Committed += Keys.Num();
		});
	TestTrue(TEXT("An actorless ownership group is accepted"), Manager.Publisher->CommitGroup(EmptyGroup));
	const auto HoldCoverage = []() -> FVoxelGameThreadContinuation
	{
		while (true)
		{
			co_await FVoxelGameThreadContinuation::Yield();
		}
	};
	Manager.CoverageContinuation = HoldCoverage();
	for (int32 Frame = 0; Frame < 32; ++Frame)
	{
		TickManager(1, {});
	}
	TestTrue(TEXT("Immutable publication preparation progresses while a coverage snapshot is pinned"), Manager.Publisher->HasActiveGroups());
	TestTrue(TEXT("A pinned coverage snapshot retains ready commits for its next boundary"), Manager.Publisher->HasReadyCommits());
	TestEqual(TEXT("Coverage keeps visibility and ownership commits frozen"), Committed, 0);
	Manager.CoverageContinuation.Reset();
	for (int32 Frame = 0; Frame < 2048 && Committed == 0; ++Frame)
	{
		Manager.MarkCoverageDirty();
		TickManager(1, {});
	}
	TestEqual(TEXT("Publication progresses across continuous coverage and retirement windows"), Committed, 1);
	Manager.Reset();
	Manager.AppliedInterestSnapshot = Module->CurrentInterest;
	Manager.AppliedInterestRevision = 1;
	Manager.bActiveCoverageFull = false;
	Manager.ActiveDirtyCoverageRects.Add({FIntPoint::ZeroValue, FIntPoint(16)});
	Manager.CoverageContinuation = HoldCoverage();
	const FIntVector RetiredKey(9999);
	const FVoxelPublishGroupKey Ticket{4, RetiredKey, 0};
	Manager.FineReady.Add(RetiredKey);
	Manager.FineRevisions.Add(RetiredKey, 1);
	Manager.FineLastWanted.Add(RetiredKey, FPlatformTime::Seconds() - 1.0);
	Manager.IndexCoverage(FVoxelViewKey{RetiredKey, 0});
	Manager.QueueRetirement(Ticket);
	for (int32 Frame = 0; Frame < 2048 && Manager.RetirementIndices.Contains(Ticket); ++Frame)
	{
		verify(BeginFrame());
		Manager.CleanupRetiredRepresentations(FPlatformTime::Seconds());
		EndFrame();
	}
	TestFalse(TEXT("局部覆盖存活时无关区域退休仍可完成"), Manager.RetirementIndices.Contains(Ticket));
	TestFalse(TEXT("退休释放已无实际 Owner 的旧 Fine 准备状态"), Manager.FineReady.Contains(RetiredKey));
	TestTrue(TEXT("退休不消费另一个覆盖续行"), Manager.CoverageContinuation.IsValid());
	TestTrue(TEXT("退休 Yield 后恢复原覆盖范围"), Manager.ActiveDirtyCoverageRects.Num() == 1 && Manager.ActiveDirtyCoverageRects[0].Min == FIntPoint::ZeroValue);
	Manager.QueueRetirement(Ticket);
	Manager.FineReady.Add(RetiredKey);
	Manager.RetirementCandidate = Ticket;
	Manager.RetirementBounds = Manager.FineCoverageRect(RetiredKey);
	Manager.RetirementCoverageRoot = Manager.CoverageIndex;
	Manager.RetirementHeightfieldRoot = Manager.HeightfieldCoverageIndex;
	Manager.RetirementContinuation = HoldCoverage();
	Manager.GetInputRoot().FineWanted.Add(RetiredKey);
	verify(BeginFrame());
	Manager.CleanupRetiredRepresentations(FPlatformTime::Seconds());
	EndFrame();
	TestFalse(TEXT("重新被需要的候选撤销旧退休续行"), Manager.RetirementContinuation.IsValid());
	TestFalse(TEXT("需求恢复撤销旧退休登记"), Manager.RetirementIndices.Contains(Ticket));
	TestTrue(TEXT("需求恢复保留原 Fine 准备状态"), Manager.FineReady.Contains(RetiredKey));
	Manager.GetInputRoot().FineWanted.Add(FIntVector::ZeroValue);
	Manager.IndexCoverage(FVoxelViewKey{FIntVector::ZeroValue, 0});
	const auto Resources = Scheduler.GetTerrainResources();
	const auto Consumer = FVoxelGenerationConsumerKey::Section(9, FGuid::NewGuid(), 1, {}, 1);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Blocker;
	const auto CapacityBefore = Resources->Snapshot();
	if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Working,
		CapacityBefore.Limits.WorkingBytes - CapacityBefore.Used[int32(EVoxelTerrainResourcePool::Working)] - 1, Blocker)) return false;
	FVoxelViewManager::FCoveragePassSnapshot BlockedSnapshot;
	auto Capture = Manager.BuildCoverageSnapshotSteps(BlockedSnapshot);
	for (int32 Step = 0; Step < 16384 && !Capture.IsComplete(); ++Step) Capture.Resume();
	TestTrue(TEXT("覆盖容量不足时结束原捕获并释放门禁"), Capture.IsComplete());
	TestFalse(TEXT("容量等待不能冒充完整空覆盖"), BlockedSnapshot.bComplete);
	Capture.Reset();
	Manager.CoverageContinuation.Reset();
	Manager.bActiveCoverageFull = true;
	const FVoxelPublishGroupKey RetryKey{2, FIntVector::ZeroValue, 0};
	const FGuid RetryGroup = Manager.BeginPublishGroup(RetryKey);
	Manager.ActiveCoveragePublishGroups = MoveTemp(Manager.OpenPublishGroups);
	Manager.CoverageContinuation = Manager.ResolveCoverageVisibilitySteps();
	{
		TGuardValue<bool> ReadScope(Manager.bCoverageReadScope, true);
		for (int32 Step = 0; Step < 16384 && !Manager.CoverageContinuation.IsComplete(); ++Step)
			Manager.CoverageContinuation.Resume();
	}
	TestTrue(TEXT("真实覆盖流程在 Working 容量不足时结束并登记重试"),
		Manager.CoverageContinuation.IsComplete() && Manager.bCoverageRetryRequested && Manager.bCoverageDirty);
	TestTrue(TEXT("未提交组原样归还，不被下一轮全量覆盖覆盖掉"),
		Manager.ActiveCoveragePublishGroups.IsEmpty() && Manager.OpenPublishGroups.FindRef(RetryKey) == RetryGroup);
	Manager.CoverageContinuation.Reset();
	TestFalse(TEXT("失败捕获退出后，同区域的结果应用与发布门禁已释放"),
		Manager.ShouldDeferCoverage(Manager.FineCoverageRect(FIntVector::ZeroValue)));
	Blocker.Reset();
	Capture = Manager.BuildCoverageSnapshotSteps(BlockedSnapshot);
	for (int32 Step = 0; Step < 16384 && !Capture.IsComplete(); ++Step) Capture.Resume();
	TestTrue(TEXT("容量释放后重新捕获完整覆盖"), Capture.IsComplete() && BlockedSnapshot.bComplete);
	Capture.Reset();
	BlockedSnapshot = {};
	TestEqual(TEXT("捕获退休后 Working 容量归还"), Resources->Snapshot().Used[int32(EVoxelTerrainResourcePool::Working)], uint64(0));
	Manager.Reset();
	Source.Capabilities = EVoxelStreamingCapability::Data | EVoxelStreamingCapability::FineVisual;
	Source.View.FineRadiusCells = 128;
	Source.View.FineVerticalHalfExtentCells = 128;
	Source.View.InitialChunkSideCells = 16;
	FVoxelInterestManager Planner;
	FVoxelInterestSet Interest = Planner.Compute(MakeArrayView(&Source, 1), Module->GetManifest(), Module->GetViewSettings());
	Interest.PublicationRevision = 1;
	QueueDesired(Interest);
	if (!TestTrue(TEXT("Budget fixture has a valid prepared interest"), Interest.PlanningError.IsEmpty() && Interest.PublicationInputs.IsValid())) return false;
	const auto Advance = [&](uint64 Revision)
	{
		verify(BeginFrame());
		Manager.bTerrainFrameBudgetActive = true;
		Manager.AdvanceInterestInputs(Revision, {});
		Manager.bTerrainFrameBudgetActive = false;
		EndFrame();
		FlushDesired();
	};
	// 原生容器扩容留下的旧耗时尖峰必须在低预算新帧恢复，仍使用完整发布游标。
	Manager.InterestMicrostepEstimateMilliseconds = 8.0;
	Advance(1);
	TestEqual(TEXT("A large interest is not applied in one publication slice"), Manager.AppliedInterestRevision, uint64(0));
	TestTrue(TEXT("首个未提交工作区持有固定初始分区模式"),
		Manager.InterestWorkspace && Manager.InterestWorkspace->Root->bInitialLayout);
	TestTrue(TEXT("The first slice does not copy the complete Fine domain"), Manager.GetInputRoot().FineWanted.Num() < Interest.FineSections->Num());
	Source.View.InitialChunkSideCells = 32;
	Source.Center.X = 128;
	Interest = Planner.Compute(MakeArrayView(&Source, 1), Module->GetManifest(), Module->GetViewSettings());
	Interest.PublicationRevision = 2;
	QueueDesired(Interest);
	if (!TestTrue(TEXT("Superseding 32-cell interest remains valid"), Interest.PlanningError.IsEmpty())) return false;
	Manager.InterestMicrostepEstimateMilliseconds = 8.0;
	for (int32 Slice = 0; Slice < 4096 && Manager.AppliedInterestRevision != 2; ++Slice) Advance(2);
	TestEqual(TEXT("A superseded cursor converges to the latest interest"), Manager.AppliedInterestRevision, uint64(2));
	TestFalse(TEXT("已有完整目标被移动替换后启用交接"), Manager.GetInputRoot().bInitialLayout);
	TestTrue(TEXT("No Fine demand from the superseded interest remains"),
		Manager.GetInputRoot().FineWanted.Num() == Interest.FineSections->Num() && Manager.GetInputRoot().FineWanted.Difference(*Interest.FineSections).IsEmpty());
	TestTrue(TEXT("The complete 32-cell Page partition is accepted together"),
		Manager.GetInputRoot().FinePagePlan.Pages.Num() == Interest.FinePagePlan->Pages.Num() &&
		Manager.GetInputRoot().FinePagePlan.SectionOwners.Num() == Interest.FinePagePlan->SectionOwners.Num());
	TestTrue(TEXT("Applied interest retains runnable admission priorities"), !Manager.AdmissionPriorities.IsEmpty());
	TestEqual(TEXT("Applied admission entries match the accepted worker snapshot"), Manager.Admissions.Num(), Interest.Admissions.Num());
	TestEqual(TEXT("The final complete snapshot was adopted"), Manager.AppliedInterestSnapshot->PublicationRevision, uint64(2));
	for (int32 Slice = 0; Slice < 4096 && Manager.CommittedWorkspaceEvents; ++Slice) Advance(2);
	if (!TestFalse(TEXT("Accepted input events finish before the next workspace begins"), Manager.CommittedWorkspaceEvents.IsValid())) return false;
	Interest.PublicationRevision = 3;
	QueueDesired(Interest);
	if (!TestTrue(TEXT("Begin the production workspace before advancing its bounded cursor"),
		Manager.BeginInterestWorkspace(Module->GetDesiredInterestSnapshot()))) return false;
	if (!TestTrue(TEXT("A complete in-flight snapshot is retained"), Manager.PendingInterestSnapshot.IsValid())) return false;
	bool bThirdSnapshotCompleted = false;
	for (uint64 Revision = 4; Revision <= 8; ++Revision)
	{
		Source.Center.X += 16;
		Interest = Planner.Compute(MakeArrayView(&Source, 1), Module->GetManifest(), Module->GetViewSettings());
		Interest.PublicationRevision = Revision;
		QueueDesired(Interest);
		Advance(Revision);
		bThirdSnapshotCompleted |= Manager.AppliedInterestRevision == 3;
		if (!bThirdSnapshotCompleted)
		{
			if (!TestTrue(TEXT("Moving layouts retain the unfinished original snapshot"), Manager.PendingInterestSnapshot.IsValid())) return false;
			TestEqual(TEXT("Moving layouts cannot restart the in-flight input"), Manager.PendingInterestSnapshot->PublicationRevision, uint64(3));
		}
	}
	for (int32 Slice = 0; Slice < 8192 && Manager.AppliedInterestRevision != 8; ++Slice)
	{
		Advance(8);
		bThirdSnapshotCompleted |= Manager.AppliedInterestRevision == 3;
	}
	TestTrue(TEXT("The original moving snapshot completes before its queued successors"), bThirdSnapshotCompleted);
	TestEqual(TEXT("The latest of several moving layouts is eventually adopted"), Manager.AppliedInterestRevision, uint64(8));
	TestFalse(TEXT("移动改变分区后恢复新旧覆盖交接"), Manager.GetInputRoot().bInitialLayout);
	TestTrue(TEXT("Latest layout owns the complete Fine partition"),
		Manager.GetInputRoot().FineWanted.Num() == Interest.FineSections->Num() && Manager.GetInputRoot().FineWanted.Difference(*Interest.FineSections).IsEmpty());
	for (const auto& Pair : Interest.Exact)
	{
		FVoxelSection* Section = Module->Runtime->FindOrAllocate(Pair.Key, 1);
		TArray<FVoxelBlockState> Blocks;
		Blocks.SetNum(4096);
		if (!Section || !Module->Runtime->PublishBase(Pair.Key, Section->Stamp, MoveTemp(Blocks), FixtureError) ||
			!Module->Runtime->PublishFinal(Pair.Key, 0, {}, {}, FixtureError)) return false;
	}
	Manager.Publisher->BeginGroup({0, FIntVector(9999), 0});
	Manager.bCoverageDirty = false;
	for (int32 Frame = 0; Frame < 8 && Scheduler.ActiveCount() == 0 && Manager.FineReady.IsEmpty(); ++Frame)
		TickManager(8, {});
	TestTrue(TEXT("An uncommitted publication cannot consume every shared operation and starve actual Fine mesh admission"),
		Scheduler.ActiveCount() > 0 || !Manager.FineReady.IsEmpty());
	const FIntVector RebuildKey = Source.Center / 16;
	if (!TestTrue(TEXT("Neighbor rebuild uses an interior demanded F0 section"), Interest.FineSections->Contains(RebuildKey))) return false;
	FVoxelSection* RebuildSection = Module->Runtime->FindSection(RebuildKey);
	Manager.Reset();
	for (int32 Slice = 0; Slice < 4096 && Manager.AppliedInterestRevision != 8; ++Slice) Advance(8);
	if (!TestEqual(TEXT("Reset restores the complete admission snapshot"), Manager.AppliedInterestRevision, uint64(8))) return false;
	Manager.FineReady.Add(RebuildKey);
	Manager.FineRevisions.Add(RebuildKey, RebuildSection->CommittedRevision);
	Manager.InvalidateNeighbors(RebuildKey - FIntVector(1, 0, 0));
	TestFalse(TEXT("Neighbor changes revoke Fine readiness"), Manager.FineReady.Contains(RebuildKey));
	FVoxelViewAdmission RebuildAdmission;
	RebuildAdmission.Kind = EVoxelViewAdmissionKind::Fine;
	RebuildAdmission.FineKey = RebuildKey;
	const FVoxelFineShardKey RebuildShard{RebuildKey * 16, 16};
	for (int32 Step = 0; Step < 16; ++Step)
	{
		Manager.TrySubmitAdmission(RebuildAdmission);
		const auto* Slot = Manager.FineShardSlots.Find(RebuildShard);
		if (Slot && Slot->bSubmitted) break;
	}
	const auto* RebuiltSlot = Manager.FineShardSlots.Find(RebuildShard);
	TestTrue(TEXT("Unchanged section revision still rebuilds invalidated neighbor geometry"),
		RebuiltSlot && RebuiltSlot->bSubmitted && Scheduler.Has(RebuiltSlot->SubmittedStamp, EVoxelTaskKind::BuildFineShard));
	Manager.Reset();
	for (int32 Slice = 0; Slice < 4096 && Manager.AppliedInterestRevision != 8; ++Slice) Advance(8);
	if (!TestEqual(TEXT("Retirement fixture restores complete admission state"), Manager.AppliedInterestRevision, uint64(8))) return false;
	Interest.PublicationRevision = 9;
	QueueDesired(Interest);
	Advance(9);
	Manager.QueueRetirement({4, FIntVector(9999), 0});
	for (int32 Frame = 0; Frame < 1024 && Manager.AppliedInterestRevision != 9; ++Frame)
	{
		TickManager(9, {});
	}
	TestEqual(
		TEXT("Retirement cannot start a coverage continuation while publication inputs are partially applied"), Manager.AppliedInterestRevision, uint64(9));
	for (int32 Slice = 0; Slice < 4096 && Manager.CommittedWorkspaceEvents; ++Slice) Advance(9);
	if (!TestFalse(TEXT("冻结拓扑域前完成旧发布事件"), Manager.CommittedWorkspaceEvents.IsValid())) return false;
	const FVoxelViewKey LocalProxy{FIntVector(2, 0, 0), 1};
	Manager.Reset();
	Scheduler.StopAndJoin();
	Manager.Reset();
	return true;
}

#endif
