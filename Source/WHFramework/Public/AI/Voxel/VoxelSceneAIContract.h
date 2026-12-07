#pragma once

#include "AI/AIRequest.h"
#include "CoreMinimal.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"

struct FVoxelRegistrySnapshot;
struct FVoxelOverlaySnapshotSet;

/** Voxel scene request and response contract; it owns no world or prefab asset. */
class WHFRAMEWORK_API FVoxelSceneAIContract
{
public:
	static bool CaptureObjects(FVoxelSceneEditContext& InOutContext, const class UVoxelModule& InVoxel, const class UInventoryModule& InInventory, FString& OutError);
	static bool BuildObjectChanges(const FVoxelSceneEditContext& InContext, class UVoxelModule& InVoxel, const class UInventoryModule& InInventory, const FString& InArguments, struct FInventoryBatchRequest& OutBatch, TArray<FIntVector>& OutPreview, FString& OutError);
	static bool CaptureWorldContext(FVoxelSceneEditContext& InOutContext, const FVoxelRegistrySnapshot& InRegistry, const FVoxelOverlaySnapshotSet& InSnapshot, const TArray<FVoxelCellEdit>& InCells, FString& OutError, const TAtomic<bool>* InCancelled = nullptr);
	static bool BuildInput(const FVoxelSceneEditContext& InContext, const FVoxelRegistrySnapshot& InRegistry, const FString& InPrompt, FAIRequestInput& OutInput, FString& OutError);
};
