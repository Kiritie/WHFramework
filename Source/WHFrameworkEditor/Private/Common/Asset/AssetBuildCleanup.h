#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"

struct FVoxelAssetBuild;

class FAssetBuildCleanup
{
public:
	static bool Recover(UObject& Source, FVoxelAssetBuild& Build, const FString& Directory, const FGuid& Id, FString& OutError);
	static bool Cleanup(UObject& Source, FVoxelAssetBuild& Build, const FString& Directory, const FGuid& Id, const FString& LegacyDirectory, FString& OutWarning);
	static void DeleteProducts(const TArray<UObject*>& Objects, TMap<FSoftObjectPath, FString>* OutReasons = nullptr);
};
