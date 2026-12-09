#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

class UVoxelAsset;

// Commits a completed bake while retaining object identities from the last
// saved build. The source must be clean: this operation saves it as well.
class FVoxelAssetBuildCommit
{
public:
	static bool Execute(UVoxelAsset& Source, const FVoxelAssetBuild& Staged, TFunctionRef<bool()> IsCancelled, FVoxelAssetBuild& OutBuild, FString& OutError);
	static bool RecoverRetired(UVoxelAsset& Source, FString& OutError);
	// Best-effort removal of superseded staging products after Execute returns.
	// A referenced or modified package is left intact.
	static bool CleanupStaged(const UVoxelAsset& Source, const FVoxelAssetBuild& Staged, const FVoxelAssetBuild& Committed, FString& OutWarning);
	static bool CleanupBuildOutputs(UVoxelAsset& Source, FString& OutWarning);
};
