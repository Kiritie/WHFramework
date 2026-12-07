#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelTemplate.generated.h"

class UVoxelAsset;

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelTemplateColorParameter
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FName PaletteName;

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FLinearColor DefaultColor = FLinearColor::White;
};

/** A named alternative made from parts already present in the template. */
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelTemplatePartOption
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Option")
	FName Name;

	/** Empty is allowed, for example for an option with no hair. */
	UPROPERTY(EditAnywhere, Category = "Option")
	TArray<FName> PartNames;
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelTemplatePartParameter
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FName DefaultOption;

	UPROPERTY(EditAnywhere, Category = "Parameter", meta = (TitleProperty = "Name"))
	TArray<FVoxelTemplatePartOption> Options;
};

/** An editable project asset that selects an authored voxel source as its template. */
UCLASS(BlueprintType, meta = (DisplayName = "Voxel Template"))
class WHFRAMEWORK_API UVoxelTemplate : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Template")
	FText DisplayName;

	UPROPERTY(EditAnywhere, Category = "Template", meta = (MultiLine = "true"))
	FText Description;

	/** Optional category from Project Settings > Asset > Voxel Templates. */
	UPROPERTY(EditAnywhere, Category = "Template")
	FName TemplateCategory;

	UPROPERTY(EditAnywhere, Category = "Template")
	TSoftObjectPtr<UVoxelAsset> TemplateAsset;

	UPROPERTY(EditAnywhere, Category = "Animation", meta = (AllowedClasses = "/Script/IKRig.IKRigDefinition", DisplayName = "SourceIKRig"))
	FSoftObjectPath SourceIKRig;

	/** Only the parameters declared here are exposed when this preset is selected. */
	UPROPERTY(EditAnywhere, Category = "Template", meta = (TitleProperty = "Name"))
	TArray<FVoxelTemplateColorParameter> ColorParameters;

	/** Each group controls visibility of its declared template parts. */
	UPROPERTY(EditAnywhere, Category = "Template", meta = (TitleProperty = "Name"))
	TArray<FVoxelTemplatePartParameter> PartParameters;
};
