#pragma once

#include "CoreMinimal.h"

class IDetailsView;
class UStruct;
class UVoxelAsset;
struct FVoxelAssetData;
struct FVoxelAssetProduct;

/** Adds source settings and references from the current saved voxel build to the details view. */
class WHFRAMEWORKEDITOR_API FVoxelAssetReferences
{
public:
	static void Register(IDetailsView& Details, UStruct* OptionsClass, UVoxelAsset* Asset);
	static FText GetProductName(const FVoxelAssetData& Data, const FVoxelAssetProduct& Product);
};
