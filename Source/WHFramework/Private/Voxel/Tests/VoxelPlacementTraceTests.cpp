#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Interaction/VoxelRaycast.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Tests/VoxelTestUtilities.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPlacementTraceTest,
	"WHFramework.Voxel.Placement.CollisionTrace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPlacementTraceTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegistrySnapshot Definitions;
	Definitions.Definitions.SetNum(3);
	Definitions.Definitions[1].TypeId = 1;
	Definitions.Definitions[1].bSolid = false;
	Definitions.Definitions[1].Shape = EVoxelShapeKind::Fluid;
	Definitions.Definitions[2].TypeId = 2;
	Definitions.Definitions[2].bSolid = true;
	Definitions.Definitions[2].Shape = EVoxelShapeKind::Slab;
	const TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry =
		MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(Definitions));
	FVoxelWorldRuntime Runtime(1, true, Registry, VoxelTest::MakeGenerator());
	FVoxelSection* Section = Runtime.FindOrAllocate(FIntVector::ZeroValue, 1);
	if (!TestNotNull(TEXT("The trace section is allocated"), Section)) return false;
	TArray<FVoxelBlockState> Base;
	Base.Init(FVoxelBlockState(), VoxelBlock::Volume);
	Base[VoxelCoord::Linear(FIntVector(4, 4, 6))] = FVoxelBlockState{1, 0};
	Base[VoxelCoord::Linear(FIntVector(4, 4, 5))] = FVoxelBlockState{2, 0};
	FString Error;
	if (!TestTrue(TEXT("The trace section publishes"), Runtime.PublishBase(FIntVector::ZeroValue, Section->Stamp, MoveTemp(Base), Error)) ||
		!TestTrue(TEXT("The trace section becomes readable"), Runtime.PublishFinal(FIntVector::ZeroValue, 0, {}, {}, Error))) return false;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	const FVector Start(403.0, 450.0, 750.0);
	const FVoxelTraceResult Selection = FVoxelRaycast::Trace(Runtime, *Registry, Shapes, Start, FVector::DownVector, 300.0, 100.0,
		EVoxelTraceGeometry::Selection);
	const FVoxelTraceResult Collision = FVoxelRaycast::Trace(Runtime, *Registry, Shapes, Start, FVector::DownVector, 300.0, 100.0,
		EVoxelTraceGeometry::Collision);
	TestTrue(TEXT("Selection still hits the fluid"), Selection.Status == EVoxelTraceStatus::Hit && Selection.Index == FIntVector(4, 4, 6));
	TestTrue(TEXT("Placement skips the non-colliding fluid and hits the slab"),
		Collision.Status == EVoxelTraceStatus::Hit && Collision.Index == FIntVector(4, 4, 5) && FMath::IsNearlyEqual(Collision.Point.Z, 550.0));
	const FVoxelTraceResult PlannedRemoval = FVoxelRaycast::TraceWithBlockReader(*Registry, Shapes, Start, FVector::DownVector, 300.0,
		100.0, EVoxelTraceGeometry::Collision, [&Runtime](const FIntVector& Position, FVoxelBlockState& State)
		{
			if (Position == FIntVector(4, 4, 5))
			{
				State = {};
				return true;
			}
			return Runtime.TryGetBlock(Position, State);
		});
	TestTrue(TEXT("Collision trace sees the planned removal without changing the runtime"), PlannedRemoval.Status == EVoxelTraceStatus::Miss);
	const FVoxelTraceResult PlannedUpperSlab = FVoxelRaycast::TraceWithBlockReader(*Registry, Shapes, Start, FVector::DownVector,
		300.0, 100.0, EVoxelTraceGeometry::Collision, [&Runtime](const FIntVector& Position, FVoxelBlockState& State)
		{
			if (Position == FIntVector(4, 4, 5))
			{
				State = {2, VoxelState::HalfMask};
				return true;
			}
			return Runtime.TryGetBlock(Position, State);
		});
	TestTrue(TEXT("Collision trace sees the planned upper slab surface"), PlannedUpperSlab.Status == EVoxelTraceStatus::Hit &&
		FMath::IsNearlyEqual(PlannedUpperSlab.Point.Z, 600.0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCrossCellModelTraceTest,
	"WHFramework.Voxel.Placement.CrossCellCustomModel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCrossCellModelTraceTest::RunTest(const FString& InParameters)
{
	FVoxelRegistrySnapshot Definitions;
	Definitions.Definitions.SetNum(3);
	FVoxelRuntimeDefinition& Model = Definitions.Definitions[1];
	Model.TypeId = 1;
	Model.Shape = EVoxelShapeKind::Custom;
	Model.bSolid = true;
	FVoxelBakedModelSection& Mesh = Model.BakedModel.AddDefaulted_GetRef();
	Mesh.PositionsCm = {FVector(70, -40, 0), FVector(70, 40, 0), FVector(70, 0, 100)};
	Mesh.Indices = {0, 1, 2};
	for (const FVector& Vertex : Mesh.PositionsCm) Definitions.CustomModelBoundsCm += Vertex;
	int32 Padding = 0;
	FString PaddingError;
	TestTrue(TEXT("Cross-cell bounds produce a streaming margin"),
		Definitions.GetCustomModelPaddingCells(100, Padding, PaddingError) && Padding == 1);
	FIntVector MinOwner;
	FIntVector MaxOwner;
	TestTrue(TEXT("Only the owner whose model reaches into the adjacent cell is selected"),
		Definitions.GetCustomModelOwnerRange(FBox(FVector(500, 410, 425), FVector(550, 490, 475)), 100, MinOwner, MaxOwner) &&
		MinOwner == FIntVector(4, 4, 4) && MaxOwner == MinOwner);
	TestFalse(TEXT("A window beyond the model's actual overhang has no owner"),
		Definitions.GetCustomModelOwnerRange(FBox(FVector(521, 410, 425), FVector(550, 490, 475)), 100, MinOwner, MaxOwner));
	TestTrue(TEXT("The owner range works across negative cell coordinates"),
		Definitions.GetCustomModelOwnerRange(FBox(FVector(-500, 410, 425), FVector(-450, 490, 475)), 100, MinOwner, MaxOwner) &&
		MinOwner == FIntVector(-6, 4, 4) && MaxOwner == MinOwner);
	FVoxelRegistrySnapshot DiagonalBounds;
	DiagonalBounds.CustomModelBoundsCm = FBox(FVector(-150, -150, 0), FVector(0, 0, 100));
	TestTrue(TEXT("Diagonal overhang uses a conservative radial margin"),
		DiagonalBounds.GetCustomModelPaddingCells(100, Padding, PaddingError) && Padding == 2);
	Definitions.Definitions[2].TypeId = 2;
	Definitions.Definitions[2].Shape = EVoxelShapeKind::FullCube;
	Definitions.Definitions[2].bSolid = true;
	const auto Registry = MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(Definitions));
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	const auto Check = [&](bool bAddBlock)
	{
		FVoxelWorldRuntime Runtime(1, true, Registry, VoxelTest::MakeGenerator());
		FVoxelSection* Section = Runtime.FindOrAllocate(FIntVector::ZeroValue, 1);
		if (!Section) return false;
		TArray<FVoxelBlockState> Base;
		Base.Init(FVoxelBlockState(), VoxelBlock::Volume);
		Base[VoxelCoord::Linear(FIntVector(4, 4, 4))] = FVoxelBlockState{1, 0};
		if (bAddBlock) Base[VoxelCoord::Linear(FIntVector(6, 4, 4))] = FVoxelBlockState{2, 0};
		FString Error;
		if (!Runtime.PublishBase(FIntVector::ZeroValue, Section->Stamp, MoveTemp(Base), Error) ||
			!Runtime.PublishFinal(FIntVector::ZeroValue, 0, {}, {}, Error)) return false;
		const FVoxelTraceResult Hit = FVoxelRaycast::Trace(Runtime, *Registry, Shapes, FVector(680, 450, 450),
			FVector(-1, 0, 0), 400.0, 100.0, EVoxelTraceGeometry::Collision);
		return Hit.Status == EVoxelTraceStatus::Hit &&
			Hit.Index == (bAddBlock ? FIntVector(6, 4, 4) : FIntVector(4, 4, 4)) &&
			(bAddBlock || Hit.PlacementIndex == FIntVector(5, 4, 4)) &&
			FMath::IsNearlyEqual(Hit.Point.X, bAddBlock ? 600.0 : 520.0);
	};
	TestTrue(TEXT("A triangle outside its owning cell remains selectable"), Check(false));
	TestTrue(TEXT("A nearer regular block occludes the cross-cell model"), Check(true));
	return true;
}

#endif
