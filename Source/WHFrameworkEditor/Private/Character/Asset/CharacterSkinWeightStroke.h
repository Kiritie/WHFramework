#pragma once

#include "Character/Asset/CharacterSourceData.h"

struct FCharacterSkinWeightHit
{
	FVector Position = FVector::ZeroVector;
	FIntVector Vertices = FIntVector(INDEX_NONE);
	int32 Part = INDEX_NONE;
};

class FCharacterSkinWeightStroke
{
public:
	FCharacterSkinWeightStroke(const FCharacterSourceData& InSource, int32 InBone, double InRadiusCm, float InStrength, bool bInErase,
		TConstArrayView<FVector> PreviewPositions = {}, int32 SoloPart = INDEX_NONE);

	bool FindHit(const FVector& LocalRayOrigin, const FVector& LocalRayDirection, FCharacterSkinWeightHit& OutHit) const;
	bool Paint(const FCharacterSkinWeightHit& Hit);
	const TMap<int32, TArray<FCharacterSourceWeight>>& GetWeights() const
	{
		return Weights;
	}
	bool Apply(FCharacterSourceData& Data) const;

private:
	bool PaintVertex(int32 Vertex, float Falloff);

	const FCharacterSourceData& Source;
	const int32 Bone;
	const FGuid BoneId;
	const double RadiusCm;
	const float Strength;
	const bool bErase;
	TArray<FVector> Positions;
	struct FTriangle
	{
		FIntVector Vertices;
		int32 Part;
	};
	TArray<FTriangle> Triangles;
	TArray<TArray<int32, TInlineAllocator<8>>> Neighbors;
	TBitArray<> ProtectedVertices;
	FBox Bounds = FBox(ForceInit);
	TMap<int32, float> StrongestSamples;
	TMap<int32, TArray<FCharacterSourceWeight>> Weights;
};
