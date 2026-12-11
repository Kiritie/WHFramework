#include "Widget/Theme/WidgetThemeEditorSettings.h"

#include "AssetToolsModule.h"
#include "Common/Asset/ScopedExternalAssetVisibility.h"
#include "IAssetTools.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Paths.h"
#include "Widget/Theme/WidgetThemeEditorService.h"

namespace
{
	const FName FolderVisibilityOwner(TEXT("WidgetThemeEditor"));
	TMap<FString, int32> ActiveExternalRoots;
}

FScopedExternalAssetVisibility::FScopedExternalAssetVisibility(const FString& ManagedDirectory)
{
	check(IsInGameThread());
	for (const FString& StyleRoot : FWidgetThemeEditorService::GetCreationRoots())
	{
		const FString Candidate = FPaths::GetPath(StyleRoot);
		if (!ManagedDirectory.StartsWith(Candidate + TEXT("/"))) continue;
		Root = Candidate;
		if (++ActiveExternalRoots.FindOrAdd(Root) == 1)
		{
			IAssetTools::Get().GetFolderPermissionList()->RemoveDenyListItem(FolderVisibilityOwner, Root);
		}
		break;
	}
}

FScopedExternalAssetVisibility::~FScopedExternalAssetVisibility()
{
	if (Root.IsEmpty() || --ActiveExternalRoots.FindChecked(Root) != 0) return;
	ActiveExternalRoots.Remove(Root);
	if (GetDefault<UWidgetThemeEditorPreferences>()->bHideExternalAssetFolders)
	{
		IAssetTools::Get().GetFolderPermissionList()->AddDenyListItem(FolderVisibilityOwner, Root);
	}
}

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
		const FString ExternalRoot = FPaths::GetPath(Root);
		if (!ActiveExternalRoots.Contains(ExternalRoot)) Visibility->AddDenyListItem(FolderVisibilityOwner, ExternalRoot);
	}
}

void UWidgetThemeEditorPreferences::ClearFolderVisibility()
{
	if (FModuleManager::Get().IsModuleLoaded("AssetTools"))
	{
		FModuleManager::GetModuleChecked<FAssetToolsModule>("AssetTools").Get().GetFolderPermissionList()->UnregisterOwner(FolderVisibilityOwner);
	}
}
