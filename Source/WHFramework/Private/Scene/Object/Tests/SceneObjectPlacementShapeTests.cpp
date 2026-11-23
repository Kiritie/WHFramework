#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Scene/Object/SceneObjectPlacement.h"
#include "Voxel/Geometry/VoxelShapeTypes.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneObjectPlacementVoxelShapeTest,
	"WHFramework.Scene.Object.PlacementVoxelShape",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSceneObjectPlacementVoxelShapeTest::RunTest(const FString&)
{
	FVoxelResolvedShape Shape;
	Shape.CollisionBoxes.Add(FBox(FVector::ZeroVector, FVector(0.9)));
	Shape.SelectionBoxes = Shape.CollisionBoxes;
	auto AddTriangle = [&Shape](const FVector& A, const FVector& B, const FVector& C)
	{
		FVoxelShapeQuad& Quad = Shape.Quads.AddDefaulted_GetRef();
		Quad.Vertices[0] = A;
		Quad.Vertices[1] = B;
		Quad.Vertices[2] = C;
		Quad.Vertices[3] = C;
	};
	const FVector Origin = FVector::ZeroVector;
	const FVector X(0.9, 0, 0);
	const FVector Y(0, 0.9, 0);
	const FVector Z(0, 0, 0.9);
	AddTriangle(Origin, Y, X);
	AddTriangle(Origin, X, Z);
	AddTriangle(Origin, Z, Y);
	AddTriangle(X, Y, Z);
	const FBox LocalBounds(FVector(-2), FVector(2));
	auto Query = [&](const FVector& Location)
	{
		return FSceneObjectPlacement::QueryVoxelShape(Shape, FIntVector::ZeroValue, 100.0, LocalBounds, FTransform(Location));
	};
	TestTrue(TEXT("Space above a sloped collision surface remains clear"), Query(FVector(60, 60, 60)) == ESceneObjectPlacementOverlap::Clear);
	TestTrue(TEXT("A box inside the solid is rejected"), Query(FVector(10, 10, 10)) == ESceneObjectPlacementOverlap::Overlap);
	TestTrue(TEXT("A box crossing the sloped surface is rejected"), Query(FVector(30, 30, 30)) == ESceneObjectPlacementOverlap::Overlap);
	Shape.CollisionBoxes[0] = FBox(FVector::ZeroVector, FVector::OneVector);
	Shape.SelectionBoxes = Shape.CollisionBoxes;
	TestTrue(TEXT("A full collision cube takes precedence over the authored surface"), Query(FVector(60, 60, 60)) == ESceneObjectPlacementOverlap::Overlap);
	Shape.CollisionBoxes.Reset();
	TestTrue(TEXT("A non-colliding shape does not block placement"), Query(FVector(10, 10, 10)) == ESceneObjectPlacementOverlap::Clear);
	Shape.Quads.Reset();
	Shape.CollisionBoxes.Add(FBox(FVector(0, 0, 0), FVector(1, 1, 0.5)));
	Shape.CollisionBoxes.Add(FBox(FVector(0.5, 0, 0.5), FVector(1, 1, 1)));
	Shape.SelectionBoxes = Shape.CollisionBoxes;
	TestTrue(TEXT("The open part above a stair remains clear"), Query(FVector(25, 50, 75)) == ESceneObjectPlacementOverlap::Clear);
	TestTrue(TEXT("The upper stair step blocks placement"), Query(FVector(75, 50, 75)) == ESceneObjectPlacementOverlap::Overlap);
	return true;
}

#endif
