#pragma once

#include "CoreMinimal.h"
#include "Voxel/Rendering/VoxelBakedModel.h"

class UVoxelAsset;

/** Convert an editor source into the model data stored by a published world voxel. */
class WHFRAMEWORKEDITOR_API FVoxelWorldModelBuilder
{
public:
	static bool Build(const UVoxelAsset& InSource, TArray<FVoxelBakedModelSection>& OutSections, FString& OutError);
};
