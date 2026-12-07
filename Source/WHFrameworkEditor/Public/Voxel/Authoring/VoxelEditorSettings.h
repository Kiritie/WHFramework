#pragma once

#include "Engine/DeveloperSettings.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelTemplate.h"
#include "VoxelEditorSettings.generated.h"

USTRUCT()
struct FVoxelTemplateBlock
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
struct FVoxelTemplateCategory
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Template")
	TSoftClassPtr<UVoxelAsset> SourceClass;

	UPROPERTY(EditAnywhere, Category = "Template")
	FName Category;

	UPROPERTY(EditAnywhere, Category = "Template")
	TSoftObjectPtr<UVoxelTemplate> DefaultTemplate;

	UPROPERTY(EditAnywhere, Category = "Template")
	TArray<TSoftObjectPtr<UVoxelTemplate>> Alternatives;

	/** Optional editable blockout when no authored template is available. Dimensions are in centimeters. */
	UPROPERTY(EditAnywhere, Category = "Template", meta = (TitleProperty = "Mesh"))
	TArray<FVoxelTemplateBlock> Blocks;
};

UCLASS(Config = Editor, DefaultConfig, meta = (DisplayName = "Voxel Editor"))
class WHFRAMEWORKEDITOR_API UVoxelEditorSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("WHFramework"); }

	UPROPERTY(Config, EditAnywhere, Category = "Templates", meta = (TitleProperty = "Category"))
	TArray<FVoxelTemplateCategory> Categories;
};
