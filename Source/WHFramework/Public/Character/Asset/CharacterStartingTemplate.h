#pragma once

#include "Character/Asset/CharacterAsset.h"
#include "CharacterStartingTemplate.generated.h"

UCLASS(meta = (DisplayName = "Character Starting Template"))
class WHFRAMEWORK_API UCharacterStartingTemplate : public UCharacterAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, AssetRegistrySearchable, Category = "Template")
	TSoftClassPtr<UCharacterAsset> TargetType;

	UPROPERTY(VisibleAnywhere, Category = "Template")
	FSoftObjectPath Origin;
};
