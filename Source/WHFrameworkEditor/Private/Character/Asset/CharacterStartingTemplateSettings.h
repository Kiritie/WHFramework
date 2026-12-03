#pragma once

#include "Engine/DeveloperSettings.h"
#include "CharacterStartingTemplateSettings.generated.h"

class USkeletalMesh;

UCLASS(Config = Editor, DefaultConfig, meta = (DisplayName = "Character Starting Templates"))
class UCharacterStartingTemplateSettings final : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Asset"); }

	UPROPERTY(Config, EditAnywhere, Category = "Starter Meshes")
	TSoftObjectPtr<USkeletalMesh> HumanMesh;
};
