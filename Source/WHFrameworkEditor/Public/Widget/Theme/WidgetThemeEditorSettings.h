#pragma once

#include "Engine/DeveloperSettings.h"
#include "GameplayTagContainer.h"
#include "WidgetThemeEditorSettings.generated.h"

/** Project-wide rules for dependencies of reusable widget styles. */
UCLASS(Config = Editor, DefaultConfig, meta = (DisplayName = "Widget Theme Editor"))
class WHFRAMEWORKEDITOR_API UWidgetThemeEditorSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("WHFramework"); }

	UPROPERTY(Config, EditAnywhere, Category = "Style Dependencies")
	TArray<FName> AllowedFrameworkNativeModules = {
		TEXT("CoreUObject"),	TEXT("Engine"),		  TEXT("UMG"),		   TEXT("SlateCore"),		TEXT("CommonUI"),		  TEXT("CommonInput"),
		TEXT("InputCore"),		TEXT("GameplayTags"), TEXT("WHFramework"), TEXT("WHFrameworkCore"), TEXT("WHFrameworkSlate"), TEXT("WHFrameworkEditor"),
		TEXT("BlueprintGraph"), TEXT("UnrealEd"),	  TEXT("Kismet"),	   TEXT("KismetCompiler"),	TEXT("UMGEditor")};
	UPROPERTY(Config, EditAnywhere, Category = "Style Dependencies")
	TArray<FString> AllowedFrameworkPluginRoots = {
		TEXT("/CommonUI"),	  TEXT("/EnhancedInput"),		TEXT("/GameplayAbilities"), TEXT("/Paper2D"), TEXT("/ProceduralMeshComponent"),
		TEXT("/StructUtils"), TEXT("/WHFrameworkUtilities")};
};

UCLASS(Config = EditorPerProjectUserSettings, meta = (DisplayName = "Widget Theme Editor"))
class WHFRAMEWORKEDITOR_API UWidgetThemeEditorPreferences : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("WHFramework"); }

	UPROPERTY(Config, EditAnywhere, Category = "Content Browser")
	bool bHideExternalAssetFolders = true;

	UPROPERTY(Config, EditAnywhere, Category = "Tags", meta = (DisplayName = "Show UI.Style prefix"))
	bool bShowStyleTagPrefix = false;

	static FText GetStyleTagDisplayName(FGameplayTag Tag);

	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;

	static void ApplyFolderVisibility();

	static void ClearFolderVisibility();
};
