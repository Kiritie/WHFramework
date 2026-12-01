#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

/** Bind model-space positions to the eligible reference-pose bone segments. */
class FVoxelAssetAutoBinding
{
public:
	bool Initialize(const TArray<FAnimationAuthoringBone>& InBones, const TArray<FGuid>& InInfluenceBones, int32 InCount, FString& OutError);
	void BindPoint(const FVector& InPosition, TArray<FVoxelAssetWeight>& OutWeights) const;

private:
	struct FBoneSegments
	{
		FGuid Bone;
		FVector Start = FVector::ZeroVector;
		TArray<FVector, TInlineAllocator<2>> Ends;
	};

	TArray<FBoneSegments> Segments;
	int32 InfluenceCount = 0;
};
