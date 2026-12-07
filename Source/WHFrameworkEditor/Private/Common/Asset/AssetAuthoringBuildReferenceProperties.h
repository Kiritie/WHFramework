#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPtr.h"
#include "AssetAuthoringBuildReferenceProperties.generated.h"

/** Single managed object reference displayed by the native asset control. */
USTRUCT()
struct FAssetAuthoringBuildReference
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category="References")
	TSoftObjectPtr<UObject> Asset;
};

/** Native Details fields backed by the saved Build record. */
USTRUCT()
struct FAssetAuthoringBuildReferenceProperties
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category="References")
	FAssetAuthoringBuildReference Asset;

	UPROPERTY(VisibleAnywhere, Category="References")
	TArray<FAssetAuthoringBuildReference> Assets;
};
