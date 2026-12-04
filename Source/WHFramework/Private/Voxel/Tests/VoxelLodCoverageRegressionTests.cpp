#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Rendering/VoxelTerrainStagePlanner.h"
#include "Voxel/Rendering/VoxelViewManager.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Rendering/VoxelHeightfieldPageBuild.h"
#include "Voxel/Tests/VoxelTestUtilities.h"
#include "Voxel/VoxelModule.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelActualSamplingLodTest,
	"WHFramework.Voxel.Rendering.ActualSamplingLOD",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelActualSamplingLodTest::RunTest(const FString& InParameters)
{
	FString Error;
	const FVoxelTerrainSpatialKey Spatial{EVoxelTerrainRepresentation::Surface, FIntVector(-1, 0, 0), 3};
	for (const int32 Step : {2, 4, 8, 16, 32, 64})
	{
		const FVoxelTerrainGeometry Geometry{Spatial, Step, -128, 256, 17, 23};
		TestTrue(TEXT("One spatial key admits multiple explicit legal sample steps"), Geometry.Validate(Error));
		TestEqual(TEXT("Actual grid and physical step cover the entire spatial node"),
			(Geometry.Key.SideCells() / Geometry.SampleStepCells) * Geometry.SampleStepCells, Geometry.Key.SideCells());
	}
	FVoxelTerrainGeometry Fine{{EVoxelTerrainRepresentation::Fine, FIntVector::ZeroValue, 0}, 1, -128, 256, 17, 23};
	TestTrue(TEXT("Fine retains exact one-cell sampling"), Fine.Validate(Error));
	Fine.SampleStepCells = 2;
	TestFalse(TEXT("Fine cannot silently adopt coarse sampling"), Fine.Validate(Error));
	FVoxelTerrainGeometry Invalid{Spatial, 1, -128, 256, 17, 23};
	TestFalse(TEXT("Proxy rejects Fine sampling"), Invalid.Validate(Error));
	Invalid.SampleStepCells = 3;
	TestFalse(TEXT("Proxy rejects non-power-of-two sampling"), Invalid.Validate(Error));
	Invalid.SampleStepCells = 256;
	TestFalse(TEXT("Sampling must divide actual spatial coverage"), Invalid.Validate(Error));

	int32 Step = 0;
	bool bFloor = false;
	TestTrue(TEXT("SSE immediately before the sixteen-cell threshold resolves"),
		VoxelStreamingGeometry::ResolveSampleStep(599, 90.0, 600, 8.0, 128, Step, bFloor, Error, 2));
	TestEqual(TEXT("Sixteen-cell sampling is ineligible before its actual pixel threshold"), Step, 8);
	TestTrue(TEXT("SSE immediately after the sixteen-cell threshold resolves"),
		VoxelStreamingGeometry::ResolveSampleStep(601, 90.0, 600, 8.0, 128, Step, bFloor, Error, 2));
	TestEqual(TEXT("Sixteen-cell sampling becomes eligible independently of spatial level"), Step, 16);
	TestTrue(TEXT("Sampling can exceed the removed legacy sixteen-cell ceiling"),
		VoxelStreamingGeometry::ResolveSampleStep(5000, 90.0, 600, 8.0, 128, Step, bFloor, Error, 2));
	TestEqual(TEXT("Distant sampling is capped by actual geometry bounds"), Step, 128);
	TestEqual(TEXT("Texture period remains independent of spatial level"), VoxelViewLod::TexturePeriodCells(32, 8.0), 8.0);

	TArray<FVoxelTerrainBuildShard> Shards;
	const FVoxelTerrainGeometry Finer{Spatial, 2, -128, 256, 17, 23};
	const FVoxelTerrainGeometry Coarser{Spatial, 4, -128, 256, 17, 23};
	TestTrue(TEXT("Finer actual geometry splits into bounded execution shards"),
		VoxelStreamingGeometry::BuildShards(Finer, 32, 64, Shards, Error));
	TestEqual(TEXT("Sixty-four samples per axis require eight bounded shards"), Shards.Num(), 8);
	TestTrue(TEXT("Same spatial coverage uses fewer shards with coarser actual sampling"),
		VoxelStreamingGeometry::BuildShards(Coarser, 32, 64, Shards, Error));
	TestEqual(TEXT("Thirty-two samples per axis fit one bounded shard"), Shards.Num(), 1);
	TestFalse(TEXT("Invalid geometry is rejected before replacing the shard plan"),
		VoxelStreamingGeometry::BuildShards(Invalid, 32, 64, Shards, Error));
	TestEqual(TEXT("Rejected sampling retains the previous shard plan"), Shards.Num(), 1);
	TestFalse(TEXT("Non-power-of-two execution limits cannot create incompatible edge windows"),
		VoxelStreamingGeometry::BuildShards(Finer, 15, 512, Shards, Error));
	TestEqual(TEXT("Rejected execution limits retain the previous shard plan"), Shards.Num(), 1);

	FVoxelHeightfieldPageBuild HeightfieldBuild;
	const FVoxelTerrainGeometry Surface{{EVoxelTerrainRepresentation::Surface, FIntVector::ZeroValue, 1}, 1, -128, 256, 17, 23};
	TestTrue(TEXT("Production heightfield page admits explicit column geometry"), HeightfieldBuild.Initialize(Surface, Error));
	const uint64 HeightfieldRetainedBytes = HeightfieldBuild.MaximumRetainedBytes();
	TestFalse(TEXT("Heightfield rejects a volume representation before replacing its state"), HeightfieldBuild.Initialize(Finer, Error));
	TestEqual(TEXT("Rejected heightfield initialization preserves the admitted geometry"), HeightfieldBuild.MaximumRetainedBytes(), HeightfieldRetainedBytes);

	FIntVector SamplingMin;
	FIntVector SamplingMax;
	const FVoxelTerrainGeometry Edge{{EVoxelTerrainRepresentation::Surface, FIntVector(MAX_int32 / 32 - 1, 0, 0), 1}, 2, -128, 256, 17, 23};
	TestTrue(TEXT("Representable geometry has valid unpadded sampling bounds"),
		VoxelStreamingGeometry::TrySamplingBounds(Edge, FIntVector::ZeroValue, FIntVector::ZeroValue, SamplingMin, SamplingMax, Error));
	const FIntVector RetainedMin = SamplingMin;
	const FIntVector RetainedMax = SamplingMax;
	TestFalse(TEXT("Sampling padding cannot overflow the integer coordinate range"),
		VoxelStreamingGeometry::TrySamplingBounds(Edge, FIntVector::ZeroValue, FIntVector(32), SamplingMin, SamplingMax, Error));
	TestFalse(TEXT("Negative sampling padding is rejected"),
		VoxelStreamingGeometry::TrySamplingBounds(Edge, FIntVector(-1, 0, 0), FIntVector::ZeroValue, SamplingMin, SamplingMax, Error));
	TestEqual(TEXT("Rejected sampling bounds preserve the previous minimum"), SamplingMin, RetainedMin);
	TestEqual(TEXT("Rejected sampling bounds preserve the previous maximum"), SamplingMax, RetainedMax);

	FVoxelTerrainStageSource Strict;
	Strict.Source.Center = FIntVector::ZeroValue;
	Strict.Source.VerticalFovDegrees = 90.0f;
	Strict.Source.ViewportHeightPixels = 600;
	Strict.OuterRadiusCells = 128;
	Strict.VerticalHalfExtentCells = 32;
	FVoxelTerrainStageSource Relaxed = Strict;
	Relaxed.Source.ViewportHeightPixels = 100;
	FVoxelTerrainStagePlan StrictPlan;
	FVoxelTerrainStagePlan CombinedPlan;
	const TArray<FVoxelTerrainStageSource> Sources{Relaxed, Strict};
	if (!TestTrue(TEXT("Production planner resolves the strict local source"),
		FVoxelTerrainStagePlanner::Build(EVoxelTerrainRepresentation::Surface, MakeArrayView(&Strict, 1),
			3, 64, -32, 64, 8.0, 17, 23, StrictPlan, Error)) ||
		!TestTrue(TEXT("Production planner resolves overlapping source projections"),
		FVoxelTerrainStagePlanner::Build(EVoxelTerrainRepresentation::Surface, Sources,
			3, 64, -32, 64, 8.0, 17, 23, CombinedPlan, Error))) return false;
	TestEqual(TEXT("Relaxed source cannot coarsen the strict spatial plan"), CombinedPlan.Pages.Num(), StrictPlan.Pages.Num());
	for (const auto& Pair : StrictPlan.Pages)
	{
		const FVoxelTerrainGeometry* Combined = CombinedPlan.Pages.Find(Pair.Key);
		TestTrue(TEXT("Overlapping sources select the strictest actual local sampling"), Combined && *Combined == Pair.Value);
	}
	TestFalse(TEXT("Near Proxy quality floor is explicitly retained"), CombinedPlan.ResolutionFloorPages.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPublisherStageAndIndexTest,
	"WHFramework.Voxel.Rendering.PublisherStageAndIndex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPublisherStageAndIndexTest::RunTest(const FString& InParameters)
{
	FString BuildError;
	(void)InParameters;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	UVoxelModule* Module = NewObject<UVoxelModule>();
	FVoxelTaskScheduler Scheduler(true);
	if (!TestTrue(TEXT("Publisher fixture owns its original World resource ledger"), Scheduler.InitializeStatistics(1))) return false;
	Scheduler.SetObservedTerrainStage(3);
	FVoxelViewPublisher Publisher(*Module, Scheduler, 1);
	const TArray<FVector> Observers{FVector::ZeroVector};
	Publisher.SetObservers(Observers);
	const auto Publication = MakeShared<FVoxelViewPublisher::FPublication>();
	Publication->Serial = 1;
	Publication->Updates.SetNum(2);
	for (int32 Index = 0; Index < 2; ++Index)
	{
		FVoxelViewSourceId SourceId = FVoxelViewSourceId::NewId();
		auto& Entry = Publisher.Entries.Add(SourceId);
		Entry.GroupKey = {1, FIntPoint(Index == 0 ? 100 : 0, 0), 1};
		Entry.Source = MakeShared<const FVoxelSectionMeshResult, ESPMode::ThreadSafe>();
		Entry.Bounds = FBox(FVector::ZeroVector, FVector(32));
		Entry.Location = FVector(Index == 0 ? 10000 : 0, 0, 0);
		auto& Update = Publication->Updates[Index];
		Update.SourceId = SourceId;
		Update.Source = Entry.Source;
		Update.Location = Entry.Location;
		Update.Bounds = Entry.Bounds;
		Update.TerrainStage = Index == 0 ? 1 : 0;
		Publication->Callbacks.Add(Entry.GroupKey, {});
	}
	Publisher.BuildGroups(Publication);
	for (int32 Step = 0; Step < 16 && !Publication->bCoveragePrepared; ++Step) Publisher.AdmitCoveragePreparation(Publication);
	TestTrue(TEXT("Uncovered initial comparison completes synchronously"), Publication->bCoveragePrepared);
	// 覆盖精化重排 owner，先前批次中的 Source 不能留在旧物理索引。
	Publisher.BuildGroups(Publication, true);
	Publisher.SortGroups(Publication);
	Publication->bGroupsPrepared = true;
	for (const auto& Update : Publication->Updates)
		TestTrue(TEXT("覆盖重排后的直接网格仍属于原Source身份"),
			Update.Source == Publisher.Entries.FindChecked(Update.SourceId).Source);
	Scheduler.SetObservedTerrainStage(0);
	for (const auto& Update : Publication->Updates)
	{
		const auto& Group = Publication->Groups[Update.GroupIndex];
		if (Update.TerrainStage != 0)
		{
			TestTrue(TEXT("Independent distant mesh is eligible at observed Stage zero"), Publisher.CanPublishGroup(Group));
			continue;
		}
		TestEqual(TEXT("A Proxy owner containing a Fine seam keeps actual Stage zero"), Publisher.GroupStage(Group), 0);
		TestTrue(TEXT("Fine-dependent Proxy publication passes the Fine gate"), Publisher.CanPublishGroup(Group));
	}
	const FVoxelPublishGroupKey FineOwner{0, FIntPoint::ZeroValue, 0};
	const FVoxelPublishGroupKey SurfaceOwner{2, FIntPoint::ZeroValue, 0};
	const auto Older = MakeShared<FVoxelViewPublisher::FPublication>();
	Older->Serial = 2;
	Older->bGroupsPrepared = true;
	Older->Groups.SetNum(3);
	Older->GroupOrder = {0, 1, 2};
	Older->Groups[0].Keys = {FineOwner};
	Older->Groups[0].Bounds = FBox(FVector::ZeroVector, FVector(16));
	Older->Groups[1].Keys = {SurfaceOwner};
	Older->Groups[1].Bounds = FBox(FVector(32, 0, 0), FVector(64, 16, 16));
	Older->Groups[2].Keys = {{2, FIntPoint(10, 0), 0}};
	Older->Groups[2].Bounds = FBox(FVector(1000, 0, 0), FVector(1100, 16, 16));
	const auto SecondGeneration = MakeShared<FVoxelViewPublisher::FPublication>();
	SecondGeneration->Serial = 3;
	SecondGeneration->bGroupsPrepared = true;
	SecondGeneration->Groups.SetNum(1);
	SecondGeneration->GroupOrder = {0};
	SecondGeneration->Groups[0].Keys = {FineOwner};
	SecondGeneration->Groups[0].Bounds = Older->Groups[0].Bounds;
	const auto Demand = MakeShared<FVoxelViewPublisher::FPublication>();
	Demand->Serial = 4;
	Demand->Groups.SetNum(1);
	Demand->GroupOrder = {0};
	Demand->Groups[0].Keys = {FineOwner, {0, FIntPoint(2, 0), 0}};
	Demand->Groups[0].Bounds = FBox(FVector::ZeroVector, FVector(64, 16, 16));
	const auto Future = MakeShared<FVoxelViewPublisher::FPublication>();
	Future->Serial = 5;
	Future->bGroupsPrepared = true;
	Future->Groups.SetNum(1);
	Future->GroupOrder = {0};
	Future->Groups[0].Keys = {{2, FIntPoint(20, 0), 0}};
	Future->Groups[0].Bounds = Older->Groups[1].Bounds;
	Publisher.Publications = {Older, SecondGeneration, Demand, Future};
	for (const auto& QueuedPublication : Publisher.Publications)
		for (const auto& Group : QueuedPublication->Groups)
			for (const auto& Key : Group.Keys) Publisher.SetOwnerActive(Key, QueuedPublication->Serial, true);
	TMap<FVoxelPublishGroupKey, FVoxelViewPublisher::FGroupPriority> DeferredPriorities;
	Publisher.DeferSaturatedGroups(Demand, DeferredPriorities);
	TestTrue(TEXT("Third Fine generation moves back to the pending area"), Demand->Groups.IsEmpty());
	Publisher.UpdateGroupPriorities(MoveTemp(DeferredPriorities));
	TestTrue(TEXT("Deferred Fine donates Stage zero to its spatial Surface predecessor"),
		Publisher.CanPublishGroup(Older->Groups[1]));
	TestTrue(TEXT("Independent Surface remains eligible without global stage gating"),
		Publisher.CanPublishGroup(Older->Groups[2]));
	TestTrue(TEXT("Newer publication eligibility is checked separately from its local dependency"),
		Publisher.CanPublishGroup(Future->Groups[0]));
	Publisher.Reset();
	FVoxelViewPublisher LogicalPublisher(*Module, Scheduler, 1);
	LogicalPublisher.SetObservers(Observers);
	bool bLogicalCommitted = false;
	LogicalPublisher.SetCommitCallbacks({}, [&bLogicalCommitted](TConstArrayView<FVoxelPublishGroupKey>)
	{
		bLogicalCommitted = true;
	});
	const FGuid LogicalGroup = LogicalPublisher.BeginGroup({1, FIntPoint::ZeroValue, 1});
	TestTrue(TEXT("Empty Proxy seam records its actual Fine dependency stage"), LogicalPublisher.SetTerrainStage(LogicalGroup, 0));
	LogicalPublisher.CommitGroup(LogicalGroup);
	int32 LogicalFrames = 0;
	while (LogicalPublisher.IsBusy() && ++LogicalFrames < 256)
	{
		auto& Frame = Module->GetTerrainFrameContext();
		Frame.Begin(1, Frame.GetFrameCounter() + 1, FPlatformTime::Seconds(), {});
		LogicalPublisher.Tick(Frame.GetPublishBudget());
		Frame.End(FPlatformTime::Seconds());
	}
	TestTrue(TEXT("Logical seam completes across bounded shared-budget frames"), LogicalFrames < 256);
	TestTrue(TEXT("Logical empty seam commits through the Fine gate without an SourceId or mesh"), bLogicalCommitted);
	Scheduler.StopAndJoin();
	LogicalPublisher.Reset();
	World->DestroyWorld(false);
	GEngine->DestroyWorldContext(World);
	return true;
}

#endif
