#pragma once

#include "Engine/DeveloperSettings.h"
#include "VoxelRuntimeSettings.generated.h"

class UVoxelMaterialSet;

UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "Voxel Runtime"))
class WHFRAMEWORK_API UVoxelRuntimeSettings : public UDeveloperSettings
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
