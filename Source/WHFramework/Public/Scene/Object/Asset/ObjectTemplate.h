#pragma once

#include "Scene/Object/Asset/ObjectAsset.h"
#include "ObjectTemplate.generated.h"

UCLASS(meta = (DisplayName = "Object Template"))
class WHFRAMEWORK_API UObjectTemplate : public UObjectAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Template", meta = (MultiLine = "true"))
	FText Description;

	UPROPERTY(VisibleAnywhere, AssetRegistrySearchable, Category = "Template")
	TSoftClassPtr<UObjectAsset> TargetType;

	UPROPERTY(VisibleAnywhere, Category = "Template")
	FSoftObjectPath Origin;
};
