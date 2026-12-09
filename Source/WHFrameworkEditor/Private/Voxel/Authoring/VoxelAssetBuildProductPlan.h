#pragma once

#include "CoreMinimal.h"
#include "Common/Asset/AssetBuildProductPlan.h"

class UVoxelAsset;

struct FVoxelAssetBuildProductPlan : FAssetBuildProductPlan
{
	static bool Create(const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FVoxelAssetBuildProductPlan& OutPlan, FString& OutError);
	bool BuildCommittedManifest(const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, const UVoxelAsset& Owner, FVoxelAssetBuild& OutBuild, FString& OutError) const;
};
