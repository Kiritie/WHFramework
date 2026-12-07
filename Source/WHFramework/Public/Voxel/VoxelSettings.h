#pragma once

#include "Engine/DeveloperSettings.h"
#include "VoxelSettings.generated.h"

class UVoxelMaterialSet;

UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "Voxel"))
class WHFRAMEWORK_API UVoxelSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override
	{
		return TEXT("WHFramework");
	}

	/** Material set used when a voxel module does not specify its own. */
	UPROPERTY(Config, EditAnywhere, Category = "Rendering")
	TSoftObjectPtr<UVoxelMaterialSet> DefaultMaterialSet;
};
