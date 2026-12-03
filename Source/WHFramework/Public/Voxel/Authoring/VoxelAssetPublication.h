#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/EngineTypes.h"
#include "VoxelAssetPublication.generated.h"

/** One built resource exposed to runtime consumers by a published definition. */
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelPublishedProduct
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	FGuid Source;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	FName Kind;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TObjectPtr<UObject> Asset;
};

/** Runtime output of the generic publisher; it has no dependency on the editable source. */
UCLASS(BlueprintType)
class WHFRAMEWORK_API UVoxelAssetPublication : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	FGuid SourceId;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	FGuid BuildId;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FVoxelPublishedProduct> Products;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPublicationSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Publication")
	FName AssetName;

	UPROPERTY(EditAnywhere, Category = "Publication")
	FString RelativePath;

	/** Clip name to publish when the build contains multiple animation products. */
	UPROPERTY(EditAnywhere, Category = "Publication")
	FName AnimationName;

	UPROPERTY(EditAnywhere, Category = "Publication")
	TObjectPtr<UObject> TargetAsset;

	UPROPERTY(EditAnywhere, Category = "Publication", meta = (EditCondition = "TargetAsset == nullptr", EditConditionHides, AllowAbstract = "false", GetAllowedClasses = "GetPublicationAssetClasses"))
	TSubclassOf<UObject> AssetClass;
};

/** Shared directory template, remapped to the source asset's content mount. */
UCLASS(BlueprintType, Config = Game, DefaultConfig, meta = (DisplayName = "Voxel Publication"))
class WHFRAMEWORK_API UVoxelAssetPublicationDefaults : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override
	{
		return TEXT("Asset");
	}

	UPROPERTY(Config, EditAnywhere, Category = "Publication", meta = (ContentDir))
	FDirectoryPath BlueprintRoot = { TEXT("/Game/Blueprints") };

	UPROPERTY(Config, EditAnywhere, Category = "Publication", meta = (ContentDir))
	FDirectoryPath AnimationRoot = { TEXT("/Game/Animations") };

	UPROPERTY(Config, EditAnywhere, Category = "Publication", meta = (ContentDir))
	FDirectoryPath DataAssetRoot = { TEXT("/Game/DataAssets") };
};
