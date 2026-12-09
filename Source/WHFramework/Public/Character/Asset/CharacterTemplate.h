#pragma once

#include "Character/Asset/CharacterAsset.h"
#include "CharacterTemplate.generated.h"

UCLASS(meta = (DisplayName = "Character Template"))
class WHFRAMEWORK_API UCharacterTemplate : public UCharacterAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Template", meta = (MultiLine = "true"))
	FText Description;

	UPROPERTY(VisibleAnywhere, AssetRegistrySearchable, Category = "Template")
	TSoftClassPtr<UCharacterAsset> TargetType;

	UPROPERTY(VisibleAnywhere, Category = "Template")
	FSoftObjectPath Origin;
};
