#pragma once

#include "CoreMinimal.h"

class UVoxelAsset;
class UVoxelAssetPreset;

/** Creates a configurable preset that references a saved voxel source. */
class WHFRAMEWORKEDITOR_API FVoxelAssetPresetCreation
{
public:
	static UVoxelAssetPreset* CreateWithDialog(UVoxelAsset& InSource, FString& OutMessage);
};
