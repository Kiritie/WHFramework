#pragma once

#include "Voxel/Authoring/VoxelAssetTypes.h"

struct FVoxelAssetLoft
{
	struct FVertex
	{
		FVector Position;
		TArray<FVoxelAssetWeight> Weights;
	};

	struct FFace
	{
		FGuid Palette;
		int32 Vertices[4];
	};

	TArray<FVertex> Vertices;
	TArray<FFace> Faces;
	TSet<const FVoxelAssetPart*> Parts;
	int32 ExposedFaces = 0;

	static bool Fit(const FVoxelAssetPart& InPart, TConstArrayView<const FVoxelAssetPart*> InParts,
		const TSet<const FVoxelAssetPart*>& InUsedParts, FVoxelAssetLoft& OutLoft);
};
