#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Runtime/VoxelOverlaySnapshot.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Tests/VoxelTestUtilities.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSceneEditingDependencyTest,
	"WHFramework.Voxel.SceneEditing.Dependencies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSceneEditingDependencyTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegistrySnapshot RegistryData;
	RegistryData.Definitions.SetNum(3);
	FVoxelRuntimeDefinition& Stone = RegistryData.Definitions[1];
	Stone.TypeId = 1;
	Stone.AssetID = FPrimaryAssetId(TEXT("Voxel"), TEXT("Stone"));
	Stone.bSolid = true;
	RegistryData.Assets.Add(Stone.AssetID, Stone.TypeId);
	FVoxelRuntimeDefinition& Pane = RegistryData.Definitions[2];
	Pane.TypeId = 2;
	Pane.AssetID = FPrimaryAssetId(TEXT("Voxel"), TEXT("Pane"));
	Pane.Shape = EVoxelShapeKind::Pane;
	RegistryData.Assets.Add(Pane.AssetID, Pane.TypeId);
	const TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry =
		MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(RegistryData));
	FVoxelOverlaySnapshotSet SnapshotSet;
	const TArray<FVoxelCellEdit> CapturedCells = {
		{FIntVector(8, 8, -1), {}, {1, 0}},
		{FIntVector(8, 8, 0), {}, {1, 0}},
		{FIntVector(9, 8, 1), {}, {0, 0}}
	};
	FVoxelSceneSnapshot Snapshot;
	FString Error;
	if (!TestTrue(TEXT("Modified scene snapshot builds"),
		FVoxelSceneEditing::MakeSnapshot(FIntVector::ZeroValue, *Registry, SnapshotSet, CapturedCells, Snapshot, Error))) return false;
	TestEqual(TEXT("Only edits at or above Z 0 are captured"), Snapshot.ObservedCells.Num(), 2);
	TestFalse(TEXT("The foundation edit is excluded"), Snapshot.ObservedCells.Contains(FIntVector(8, 8, -1)));
	TestTrue(TEXT("A removed block remains in the snapshot"), Snapshot.ObservedCells.Contains(FIntVector(9, 8, 1)));
	FVoxelWorldRuntime Runtime(1, true, Registry, VoxelTest::MakeGenerator());
	FVoxelSection* Section = Runtime.FindOrAllocate(FIntVector::ZeroValue, 1);
	if (!TestNotNull(TEXT("The edited section is allocated"), Section)) return false;
	const FVoxelSectionStamp Stamp = Section->Stamp;
	const FIntVector Neighbor(9, 8, 8);
	TArray<FVoxelBlockState> Base;
	Base.Init(FVoxelBlockState(), VoxelBlock::Volume);
	Base[VoxelCoord::Linear(Neighbor)] = FVoxelBlockState{2, 0};
	if (!TestTrue(TEXT("Base section publishes"), Runtime.PublishBase(FIntVector::ZeroValue, Stamp, MoveTemp(Base), Error)) ||
		!TestTrue(TEXT("Final section publishes"), Runtime.PublishFinal(FIntVector::ZeroValue, 0, {}, {}, Error))) return false;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSceneEditContext Context;
	Context.Min = FIntVector::ZeroValue;
	Context.Max = FIntVector(9, 16, 16);
	Context.AllowedTypes.Add(Registry->Definitions[1].AssetID);
	Context.bHasWorldContext = true;
	Context.bObservedCellsComplete = true;
	const FString Proposal = TEXT(R"JSON({"Summary":"place a block","Cells":[{"X":8,"Y":8,"Z":8,"Type":"Voxel:Stone","State":0}]})JSON");
	TArray<FVoxelCellEdit> Candidate;
	FString Summary;
	Context.Min.Z = -1;
	const FString BelowGround = TEXT(R"JSON({"Summary":"below ground","Cells":[{"X":8,"Y":8,"Z":-1,"Type":"Voxel:Stone","State":0}]})JSON");
	TestFalse(TEXT("Scene editing excludes cells below world Z 0"),
		FVoxelSceneEditing::BuildPlan(Context, *Registry, Runtime, Shapes, BelowGround, Candidate, Summary, Error));
	TestTrue(TEXT("The rejection identifies the excluded layer"), Error.Contains(TEXT("below Z 0")));
	Context.Min.Z = 0;
	TestFalse(TEXT("A dependent pane update cannot leave the edit bounds"),
		FVoxelSceneEditing::BuildPlan(Context, *Registry, Runtime, Shapes, Proposal, Candidate, Summary, Error));
	Context.Max = FIntVector(16, 16, 16);
	if (!TestTrue(TEXT("The same edit accepts the pane dependency within bounds"),
		FVoxelSceneEditing::BuildPlan(Context, *Registry, Runtime, Shapes, Proposal, Candidate, Summary, Error))) return false;
	TestEqual(TEXT("The plan contains the requested block and its pane dependency"), Candidate.Num(), 2);
	FVoxelPreparedEdit Prepared;
	if (!TestTrue(TEXT("A concurrent pane modification prepares"), Runtime.PrepareEdit({{Neighbor, {2, 0}, {2, 2048}}}, {}, Prepared, Error))) return false;
	FVoxelEditBatch Batch;
	if (!TestTrue(TEXT("A concurrent pane modification commits"), Runtime.CommitPreparedEdit(MoveTemp(Prepared), Batch, Error))) return false;
	TestFalse(TEXT("A dependency changed after the snapshot is rejected"),
		FVoxelSceneEditing::BuildPlan(Context, *Registry, Runtime, Shapes, Proposal, Candidate, Summary, Error));
	TestTrue(TEXT("The rejection identifies the changed dependency"), Error.Contains(TEXT("dependent block changed")));
	return true;
}

#endif
