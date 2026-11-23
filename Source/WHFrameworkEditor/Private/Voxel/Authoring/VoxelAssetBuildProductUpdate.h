#pragma once

#include "CoreMinimal.h"

class USkeleton;
class USkeletalMesh;

// Applies one staged product to its existing object. Package saving and
// multi-product rollback are the responsibility of the build transaction.
struct FVoxelAssetBuildProductUpdate
{
	static bool Supports(FName Kind);
	static bool Apply(FName Kind, UObject& Existing, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError);
	static bool RebindNew(FName Kind, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError);
	static bool ApplySkeletonPose(USkeleton& Existing, USkeleton& Staged, const USkeletalMesh& StagedMesh, FString& OutError);
};
