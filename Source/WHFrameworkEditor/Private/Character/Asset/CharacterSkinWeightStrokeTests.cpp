#include "Character/Asset/CharacterSkinWeightStroke.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterSkinWeightStrokeTest, "WHFramework.Character.Asset.SkinWeightStroke",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterSkinWeightStrokeTest::RunTest(const FString& Parameters)
{
	FCharacterSourceData Data;
	Data.Bones.AddDefaulted(2);
	Data.Bones[0].Id = FGuid::NewGuid();
	Data.Bones[1].Id = FGuid::NewGuid();
	for (int32 Layer = 0; Layer < 2; ++Layer)
	{
		const float Height = static_cast<float>(Layer);
		const FVector3f Positions[] = {{0.f, 0.f, Height}, {1.f, 0.f, Height}, {0.f, 1.f, Height}};
		FCharacterSourceFace& Face = Data.Faces.AddDefaulted_GetRef();
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			FCharacterSourceCorner& SourceCorner = Data.Corners.AddDefaulted_GetRef();
			Face.Corners[Corner] = Data.Corners.Num() - 1;
			SourceCorner.Vertex = Data.Vertices.Num();
			FCharacterSourceVertex& Vertex = Data.Vertices.AddDefaulted_GetRef();
			Vertex.Position = Positions[Corner];
			Vertex.Weights.Add({0, 1.0f});
		}
	}
	FCharacterSkinWeightStroke Stroke(Data, 1, 2.0, 0.5f, false);
	FCharacterSkinWeightHit Hit;
	if (!TestTrue(TEXT("Find the nearest ray-hit triangle"), Stroke.FindHit(FVector(0.25, 0.25, 5.0), -FVector::UpVector, Hit)))
	{
		return false;
	}
	TestTrue(TEXT("Hit identifies the upper triangle"), Hit.Vertices == FIntVector(3, 4, 5));
	TestTrue(TEXT("Paint stages neighboring vertex weights"), Stroke.Paint(Hit));
	TestFalse(TEXT("Repeated identical sample does not accumulate"), Stroke.Paint(Hit));
	TestEqual(TEXT("Nearby disconnected surface is untouched"), Stroke.GetWeights().Num(), 3);
	TestEqual(TEXT("Staging leaves source weights intact"), Data.Vertices[3].Weights.Num(), 1);
	TestTrue(TEXT("Commit writes staged weights"), Stroke.Apply(Data));
	for (int32 Vertex = 0; Vertex < Data.Vertices.Num(); ++Vertex)
	{
		const TArray<FCharacterSourceWeight>& Weights = Data.Vertices[Vertex].Weights;
		TestEqual(TEXT("Only connected vertices receive a second influence"), Weights.Num(), Vertex < 3 ? 1 : 2);
		float Total = 0.f;
		for (const FCharacterSourceWeight& Weight : Weights)
		{
			Total += Weight.Weight;
		}
		TestTrue(TEXT("Committed weights sum to one"), FMath::IsNearlyEqual(Total, 1.f));
	}
	FCharacterSkinWeightStroke EraseLeaf(Data, 1, 2.0, 1.0f, true);
	const FCharacterSkinWeightHit VertexHit{FVector(0.0, 0.0, 1.0), FIntVector(3, 4, 5)};
	TestTrue(TEXT("Erase stages weights"), EraseLeaf.Paint(VertexHit));
	TestTrue(TEXT("Commit erasing selected influence"), EraseLeaf.Apply(Data));
	TestTrue(TEXT("A full-strength dab removes the selected influence at its center"), Data.Vertices[3].Weights.Num() == 1 &&
		Data.Vertices[3].Weights[0].Bone == 0 && FMath::IsNearlyEqual(Data.Vertices[3].Weights[0].Weight, 1.f));
	FCharacterSkinWeightStroke EraseLast(Data, 0, 0.5, 1.0f, true);
	const FCharacterSkinWeightHit SoleInfluenceHit{FVector::ZeroVector, FIntVector(0, 1, 2)};
	TestFalse(TEXT("Erase retains the final valid influence"), EraseLast.Paint(SoleInfluenceHit));
	return true;
}

#endif
