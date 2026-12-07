#pragma once

#include "CoreMinimal.h"
#include "ObjectAssetPublication.generated.h"

USTRUCT()
struct WHFRAMEWORK_API FObjectAssetPublicationProductOptions
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Publication")
	bool bIncludeAnimations = true;
};
