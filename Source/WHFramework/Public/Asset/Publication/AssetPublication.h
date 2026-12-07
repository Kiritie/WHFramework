#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Engine/DeveloperSettings.h"
#include "Engine/EngineTypes.h"
#include "AssetPublication.generated.h"

/** One built resource exposed to runtime consumers by a published definition. */
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FAssetPublicationProduct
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
class WHFRAMEWORK_API UAssetPublication : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	FGuid SourceId;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	FGuid BuildId;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FAssetPublicationProduct> Products;
};

/** Shared publication roots, remapped to the source asset's content mount. */
UCLASS(BlueprintType, Config = Game, DefaultConfig, meta = (DisplayName = "Asset"))
class WHFRAMEWORK_API UAssetPublicationSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("WHFramework"); }

	UPROPERTY(Config, EditAnywhere, Category = "Publication Paths", meta = (ContentDir))
	FDirectoryPath BlueprintRoot = { TEXT("/Game/Blueprints") };

	UPROPERTY(Config, EditAnywhere, Category = "Publication Paths", meta = (ContentDir))
	FDirectoryPath AnimationRoot = { TEXT("/Game/Animations") };

	UPROPERTY(Config, EditAnywhere, Category = "Publication Paths", meta = (ContentDir))
	FDirectoryPath DataAssetRoot = { TEXT("/Game/DataAssets") };
};

USTRUCT()
struct WHFRAMEWORK_API FAssetPublicationMeshPlacement
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Publication")
	FTransform MeshTransform = FTransform::Identity;
};
