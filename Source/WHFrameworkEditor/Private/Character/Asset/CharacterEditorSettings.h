#pragma once

#include "Engine/DeveloperSettings.h"
#include "CharacterEditorSettings.generated.h"

class USkeletalMesh;

UCLASS(Config = Editor, DefaultConfig, meta = (DisplayName = "Character Editor"))
class UCharacterEditorSettings final : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("WHFramework"); }

	UPROPERTY(Config, EditAnywhere, Category = "Templates")
	TSoftObjectPtr<USkeletalMesh> HumanMesh;
};
