#pragma once

#include "CoreMinimal.h"

class UVoxelAsset;
class UVoxelTemplate;

/** Creates a configurable preset that references a saved voxel source. */
class WHFRAMEWORKEDITOR_API FVoxelTemplateCreation
{
public:
	static UVoxelTemplate* CreateWithDialog(UVoxelAsset& InSource, FString& OutMessage);
};
