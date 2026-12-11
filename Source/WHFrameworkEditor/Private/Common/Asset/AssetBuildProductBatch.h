#pragma once

#include "CoreMinimal.h"
#include "Engine/SkeletalMesh.h"
#include "UObject/StrongObjectPtr.h"
#include "Common/Asset/AssetBuildProductPlan.h"
#include "Voxel/Authoring/VoxelAssetSkeletonSnapshot.h"

// In-memory portion of a build transaction. This does not save packages or
// replace the source manifest; callers must coordinate those durable changes.
class FAssetBuildProductBatch
{
public:
	bool Capture(const FAssetBuildProductPlan& Plan, FString& OutError);
	bool Apply(TFunctionRef<bool()> IsCancelled, FString& OutError, const TMap<FName, FName>& MontageSlotGroups = {});
	// Caller prepares durable backups before saving and handles rollback if a
	// save fails. Products are visited in the same dependency order as Apply.
	bool Save(TFunctionRef<bool(UObject&, FString&)> SaveProduct, TFunctionRef<bool()> IsCancelled, FString& OutError);
	bool Restore(FString& OutError);

private:
	struct FEntry
	{
		FGuid Source;
		FName Kind;
		TStrongObjectPtr<UObject> Existing;
		TStrongObjectPtr<UObject> Staged;
		TStrongObjectPtr<UObject> Backup;
		TStrongObjectPtr<USkeletalMesh> StagedMesh;
		TUniquePtr<FVoxelAssetSkeletonSnapshot> SkeletonSnapshot;
		TMap<FName, FName> PreviousSlotGroups;
		bool bNew = false;
		bool bNeedsRestore = false;
	};
	TArray<TUniquePtr<FEntry>> Entries;
	TMap<UObject*, UObject*> References;
	TArray<TStrongObjectPtr<UObject>> KeepAlive;
	bool bCaptured = false;
	bool bStarted = false;
	bool bNativeModel = false;
};
