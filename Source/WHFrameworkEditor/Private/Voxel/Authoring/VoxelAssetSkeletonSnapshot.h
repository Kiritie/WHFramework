#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class USkeleton;

// Captures the skeleton and loaded animation objects that UE may remap when
// the hierarchy changes, including their owned animation data objects.
class FVoxelAssetSkeletonSnapshot
{
public:
	bool Capture(USkeleton& Skeleton, FString& OutError);
	bool Restore(FString& OutError);

private:
	struct FObjectState
	{
		TStrongObjectPtr<UObject> Object;
		TArray<uint8> Bytes;
	};
	TStrongObjectPtr<USkeleton> Target;
	TArray<TUniquePtr<FObjectState>> Objects;
};
