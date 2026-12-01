#pragma once
#include "UObject/PrimaryAssetId.h"
#include "CoreMinimal.h"
#include "Voxel/Runtime/VoxelRuntimeDefinition.h"
class UVoxelData;
struct WHFRAMEWORK_API FVoxelRegistrySnapshot
{
    TArray<FVoxelRuntimeDefinition> Definitions;
    TMap<FName,uint16> Names;
    TMap<FPrimaryAssetId,uint16> Assets;
	/** Bounds of all custom model vertices including their configured offsets, in centimeters. */
	FBox CustomModelBoundsCm = FBox(ForceInit);
    uint64 Hash=0;
    uint64 SuperflatSupportHash=0;
    const FVoxelRuntimeDefinition* Find(uint16 Type)const;
    const FVoxelRuntimeDefinition* Find(FName Name)const;
    const FVoxelRuntimeDefinition* Find(const FPrimaryAssetId& Asset)const;
    bool IsValid(FVoxelBlockState S)const;
	bool GetCustomModelPaddingCells(int32 BlockSizeCm, int32& OutPadding, FString& OutError) const;
	bool GetCustomModelOwnerRange(const FBox& InWorldBounds, double InBlockSizeCm, FIntVector& OutMin, FIntVector& OutMax) const;
};
class WHFRAMEWORK_API FVoxelRegistry
{
public:
    bool Build(const TArray<UVoxelData*>& Assets,bool bRendering,FString& Error);
    TSharedPtr<const FVoxelRegistrySnapshot,ESPMode::ThreadSafe> GetSnapshot()const{return Published;}
    void Reset(){Published.Reset();}
private:
    TSharedPtr<const FVoxelRegistrySnapshot,ESPMode::ThreadSafe> Published;
};
