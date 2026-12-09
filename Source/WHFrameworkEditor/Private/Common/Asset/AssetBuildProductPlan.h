#pragma once

#include "UObject/StrongObjectPtr.h"
#include "Common/Asset/AssetBuild.h"

// A replacement keeps the existing UObject and package identity.
struct FAssetBuildProductReplacement
{
	FGuid Source;
	FName Kind;
	FSoftObjectPath Staged;
	FSoftObjectPath Existing;
};

struct FAssetBuildProductPlan
{
	TArray<FAssetBuildProductReplacement> Replacements;
	TArray<FVoxelAssetProduct> NewProducts;
	TArray<FVoxelAssetProduct> RemovedProducts;
	bool bNativeModel = false;

	bool ResolveReferences(TMap<UObject*, UObject*>& OutReferences, TArray<TStrongObjectPtr<UObject>>& OutKeepAlive, FString& OutError) const;
};
