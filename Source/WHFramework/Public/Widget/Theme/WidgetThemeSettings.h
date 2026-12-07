#pragma once
#include "Engine/DeveloperSettings.h"
#include "Widget/Theme/WidgetTheme.h"
#include "WidgetThemeSettings.generated.h"

UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "Widget Theme"))
class WHFRAMEWORK_API UWidgetThemeSettings : public UDeveloperSettings
{
	GENERATED_BODY()
public:
	UWidgetThemeSettings();

	UPROPERTY(Config, EditAnywhere, Category = "Themes")
	TSoftObjectPtr<UWidgetTheme> DefaultTheme;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonButtonStyleN> ButtonStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonTextStyle> TextStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonBrushStyle> BrushStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonInputStyle> InputStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonToggleStyle> ToggleStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonRangeStyle> RangeStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonProgressStyle> ProgressStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonScrollStyle> ScrollStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonBorderStyle> BorderStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonTextScrollStyle> TextScrollStyleBase;

	UPROPERTY(Config, EditAnywhere, Category = "Style Bases", meta = (AllowAbstract = "true"))
	TSubclassOf<UCommonWindowStyle> WindowStyleBase;

	UClass* GetStyleBase(EWidgetStyleKind Kind) const;

	UPROPERTY(Config, EditAnywhere, Category = "Themes")
	TArray<TSoftObjectPtr<UWidgetTheme>> AvailableThemes;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& Event) override;
#endif

	virtual FName GetCategoryName() const override
	{
		return TEXT("WHFramework");
	}
};
