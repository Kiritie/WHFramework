#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelAssetPreset.generated.h"

class UVoxelAsset;

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelPresetColorParameter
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
struct WHFRAMEWORK_API FVoxelPresetPartOption
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Option")
	FName Name;

	/** Empty is allowed, for example for an option with no hair. */
	UPROPERTY(EditAnywhere, Category = "Option")
	TArray<FName> PartNames;
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelPresetPartParameter
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Parameter")
	FName DefaultOption;

	UPROPERTY(EditAnywhere, Category = "Parameter", meta = (TitleProperty = "Name"))
	TArray<FVoxelPresetPartOption> Options;
};

/** An editable project asset that selects an authored voxel source as its template. */
UCLASS(BlueprintType, meta = (DisplayName = "Voxel Starting Template"))
class WHFRAMEWORK_API UVoxelAssetPreset : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Preset")
	FText DisplayName;

	UPROPERTY(EditAnywhere, Category = "Preset", meta = (MultiLine = "true"))
	FText Description;

	/** Optional category from Project Settings > Asset > Voxel Starting Templates. */
	UPROPERTY(EditAnywhere, Category = "Preset")
	FName StartingCategory;

	UPROPERTY(EditAnywhere, Category = "Preset")
	TSoftObjectPtr<UVoxelAsset> TemplateAsset;

	/** Only the parameters declared here are exposed when this preset is selected. */
	UPROPERTY(EditAnywhere, Category = "Preset", meta = (TitleProperty = "Name"))
	TArray<FVoxelPresetColorParameter> ColorParameters;

	/** Each group controls visibility of its declared template parts. */
	UPROPERTY(EditAnywhere, Category = "Preset", meta = (TitleProperty = "Name"))
	TArray<FVoxelPresetPartParameter> PartParameters;
};
