#include "Widget/Theme/WidgetThemeEditorSettings.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Paths.h"
#include "Widget/Theme/WidgetThemeEditorService.h"

FText UWidgetThemeEditorPreferences::GetStyleTagDisplayName(FGameplayTag Tag)
{
	if (!Tag.IsValid())
	{
		return FText::GetEmpty();
	}
	FString Name = Tag.ToString();
	if (!GetDefault<UWidgetThemeEditorPreferences>()->bShowStyleTagPrefix)
	{
		Name.RemoveFromStart(TEXT("UI.Style."), ESearchCase::CaseSensitive);
	}
	return FText::FromString(Name);
}

void UWidgetThemeEditorPreferences::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	Super::PostEditChangeProperty(Event);
	ApplyFolderVisibility();
}

void UWidgetThemeEditorPreferences::ApplyFolderVisibility()
{
	ClearFolderVisibility();
	if (!GetDefault<UWidgetThemeEditorPreferences>()->bHideExternalAssetFolders)
	{
		return;
	}
	auto& Visibility = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get().GetFolderPermissionList();
	for (const FString& Root : FWidgetThemeEditorService::GetCreationRoots())
	{
		Visibility->AddDenyListItem(TEXT("WidgetThemeEditor"), FPaths::GetPath(Root));
	}
}

void UWidgetThemeEditorPreferences::ClearFolderVisibility()
{
	if (FModuleManager::Get().IsModuleLoaded("AssetTools"))
	{
		FModuleManager::GetModuleChecked<FAssetToolsModule>("AssetTools").Get().GetFolderPermissionList()->UnregisterOwner(TEXT("WidgetThemeEditor"));
	}
}
