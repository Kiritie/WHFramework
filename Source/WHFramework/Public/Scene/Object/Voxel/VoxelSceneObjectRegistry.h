#pragma once

#include "CoreMinimal.h"
#include "Voxel/Runtime/VoxelBlockState.h"
#include "Scene/Object/Voxel/VoxelSceneObjectData.h"

class FVoxelWorldRuntime;
struct FVoxelRegistrySnapshot;
class FVoxelShapeRegistry;

struct WHFRAMEWORK_API FVoxelSceneObjectInstance
{
	FPrimaryAssetId DefinitionId;
	FIntVector Anchor = FIntVector::ZeroValue;
	uint8 Yaw = 0;
	bool bActive = false;
	bool bLocked = false;

	FGuid InstanceId;

};

struct WHFRAMEWORK_API FVoxelSceneObjectDataRuntime
{
	FPrimaryAssetId Id;
	FName UseAction;
	TArray<FVoxelSceneObjectPart> Parts;
	EVoxelSceneObjectSupportMode SupportMode = EVoxelSceneObjectSupportMode::None;
	FIntVector Dimensions = FIntVector(1, 1, 1);
	FIntVector MinPartOffset = FIntVector::ZeroValue;
	FIntVector MaxPartOffset = FIntVector::ZeroValue;
	FIntVector BackSupportDirection = FIntVector(0, -1, 0);
	bool bSwitch = false;
	TWeakObjectPtr<UVoxelSceneObjectData> Source;
};

class WHFRAMEWORK_API FVoxelSceneObjectRegistry
{
public:
	static constexpr int32 MaximumPartOffsetCells = 32;
	static constexpr int32 MaximumFootprintCells = 1024;

	bool Build(const TArray<UVoxelSceneObjectData*>& InDefinitions, FString& OutError);
	void Reset();
	const FVoxelSceneObjectDataRuntime* Find(const FPrimaryAssetId& InId) const;
	const TMap<FPrimaryAssetId, FVoxelSceneObjectDataRuntime>& GetDefinitions() const { return Definitions; }
	static bool HasSupport(const FVoxelSceneObjectDataRuntime& InDefinition, const FIntVector& InAnchor, uint8 InYaw, const FVoxelRegistrySnapshot& InBlocks, const FVoxelShapeRegistry& InShapes, TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InRead, bool& OutReady);
	static FIntVector Rotate(const FIntVector& InOffset, uint8 InYaw);
	static int32 FindPartAtCell(const FVoxelSceneObjectDataRuntime& InDefinition, const FIntVector& InAnchor, uint8 InYaw, const FIntVector& InCell);

private:
	TMap<FPrimaryAssetId, FVoxelSceneObjectDataRuntime> Definitions;
};
