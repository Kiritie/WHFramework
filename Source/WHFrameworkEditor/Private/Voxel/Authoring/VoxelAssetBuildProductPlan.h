#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

class UVoxelAsset;

// Product identity is (source GUID, kind); paths are output locations and
// change when a build is staged. External products are never overwritten.
struct FVoxelAssetProductReplacement
{
	FGuid Source;
	FName Kind;
	FSoftObjectPath Staged;
	FSoftObjectPath Existing;
};

struct FVoxelAssetBuildProductPlan
{
	TArray<FVoxelAssetProductReplacement> Replacements;
	TArray<FVoxelAssetProduct> NewProducts;
	TArray<FVoxelAssetProduct> RemovedProducts;

	static bool Create(const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FVoxelAssetBuildProductPlan& OutPlan, FString& OutError);
	bool ResolveReferences(TMap<UObject*, UObject*>& OutReferences, TArray<TStrongObjectPtr<UObject>>& OutKeepAlive, FString& OutError) const;
	bool BuildCommittedManifest(const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, const UVoxelAsset& Owner, FVoxelAssetBuild& OutBuild, FString& OutError) const;
};
