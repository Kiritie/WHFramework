#pragma once

#include "Engine/DataAsset.h"
#include "AssetCreationPlanTestDefinition.generated.h"

/** Isolated assets used to exercise independent saves of two related field owners. */
UCLASS(NotBlueprintable)
class UAssetCreationPlanTestDefinition : public UPrimaryDataAsset
{
	GENERATED_BODY()
public:
	UPROPERTY()
	TObjectPtr<UAssetCreationPlanTestDefinition> First;

	UPROPERTY()
	TObjectPtr<UAssetCreationPlanTestDefinition> Last;

	UPROPERTY()
	int32 FirstValue = 0;

	UPROPERTY()
	int32 LastValue = 0;
};
