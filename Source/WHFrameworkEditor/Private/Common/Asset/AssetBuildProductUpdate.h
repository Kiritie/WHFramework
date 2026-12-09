#pragma once

#include "CoreMinimal.h"

class USkeleton;
class USkeletalMesh;

// Applies one staged product to its existing object. Package saving and
// multi-product rollback are the responsibility of the build transaction.
struct FAssetBuildProductUpdate
{
	static bool Supports(FName Kind, bool bNativeModel = false);
	static bool Apply(FName Kind, UObject& Existing, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError, bool bNativeModel = false);
	static bool RebindNew(FName Kind, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError, bool bNativeModel = false);
	static bool ApplySkeletonPose(USkeleton& Existing, USkeleton& Staged, const USkeletalMesh& StagedMesh, FString& OutError);
};
