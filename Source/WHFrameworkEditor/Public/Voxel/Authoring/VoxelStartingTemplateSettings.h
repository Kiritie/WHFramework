#pragma once

#include "Engine/DeveloperSettings.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetPreset.h"
#include "VoxelStartingTemplateSettings.generated.h"

USTRUCT()
struct FVoxelStartingBlock
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Template")
	FName Mesh;

	UPROPERTY(EditAnywhere, Category = "Template")
	FVector Minimum = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Template")
	FVector Size = FVector::OneVector;
};

USTRUCT()
struct FVoxelStartingCategory
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Template")
	TSoftClassPtr<UVoxelAsset> SourceClass;

	UPROPERTY(EditAnywhere, Category = "Template")
	FName Category;

	UPROPERTY(EditAnywhere, Category = "Template")
	TSoftObjectPtr<UVoxelAssetPreset> DefaultTemplate;

	UPROPERTY(EditAnywhere, Category = "Template")
	TArray<TSoftObjectPtr<UVoxelAssetPreset>> Alternatives;

	/** Optional editable blockout when no authored template is available. Dimensions are in centimeters. */
	UPROPERTY(EditAnywhere, Category = "Template", meta = (TitleProperty = "Mesh"))
	TArray<FVoxelStartingBlock> Blocks;
};

UCLASS(Config = Editor, DefaultConfig, meta = (DisplayName = "Voxel Starting Templates"))
class WHFRAMEWORKEDITOR_API UVoxelStartingTemplateSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Asset"); }

	UPROPERTY(Config, EditAnywhere, Category = "Templates", meta = (TitleProperty = "Category"))
	TArray<FVoxelStartingCategory> Categories;
};
