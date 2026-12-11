#pragma once

#include "CoreMinimal.h"

struct FVoxelAssetBuild;

class FAssetNativeBuildCommit
{
public:
	static bool Execute(UObject& Source, FVoxelAssetBuild& Previous, FVoxelAssetBuild& Staged, const FString& Directory,
		TFunctionRef<bool(const FVoxelAssetBuild&, FString&)> Validate, FString& OutError,
		const TMap<FName, FName>& MontageSlotGroups = {});
};
