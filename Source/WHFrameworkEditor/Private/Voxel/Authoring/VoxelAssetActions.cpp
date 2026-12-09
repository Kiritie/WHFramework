#include "Voxel/Authoring/VoxelAssetActions.h"

#include "AssetToolsModule.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterTemplate.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectTemplate.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Containers/Ticker.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/CoreDelegates.h"
#include "IAssetTools.h"
#include "ToolsetRegistry/UToolsetRegistry.h"
#include "ToolMenus.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetCommands.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetEditorToolset.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Voxel/Authoring/VoxelAssetThumbnailRenderer.h"
#include "VoxelAssetIconSource.h"
#include "Voxel/Authoring/SVoxelAssetAI.h"
#include "Voxel/Authoring/VoxelTemplateCreation.h"
#include "Voxel/Authoring/VoxelTemplate.h"
#include "ContentBrowserMenuContexts.h"
#include "Misc/MessageDialog.h"

#define LOCTEXT_NAMESPACE "VoxelAssetActions"

namespace VoxelAssetEditorRegistration
{
	TSharedPtr<IAssetTypeActions> Actions;
	FDelegateHandle MenuHandle;
	FDelegateHandle ExtraDeleteHandle;
	FDelegateHandle CanDeleteHandle;
	FDelegateHandle AssetsDeletedHandle;
	FDelegateHandle ToolsetRegistrationHandle;
	FTSTicker::FDelegateHandle CleanupTickerHandle;
	struct FPendingOwnedDirectory
	{
		FString Directory;
		TWeakObjectPtr<UObject> Owner;
	};
	TMap<FString, FPendingOwnedDirectory> PendingDirectories;
	TMap<FString, FPendingOwnedDirectory> DirectoriesToCleanup;

	void RegisterToolset()
	{
		if (UToolsetRegistry::IsAvailable()) UToolsetRegistry::RegisterToolsetClass(UVoxelAssetEditorToolset::StaticClass());
	}

	bool FindOwnedAssets(IAssetRegistry& InRegistry, const FString& InDirectory, TArray<FAssetData>& OutAssets)
	{
		InRegistry.ScanPathsSynchronous({InDirectory}, true, true);
		FARFilter Filter;
		Filter.PackagePaths.Add(FName(*InDirectory));
		Filter.bRecursivePaths = true;
		return InRegistry.GetAssets(Filter, OutAssets, false);
	}

	bool HasUnindexedPackages(const FString& InDirectory, const TArray<FAssetData>& InAssets)
	{
		FString Placeholder;
		if (!FPackageName::TryConvertLongPackageNameToFilename(InDirectory / TEXT("Placeholder"), Placeholder, TEXT(".uasset"))) return true;
		TSet<FName> IndexedPackages;
		for (const FAssetData& Asset : InAssets) IndexedPackages.Add(Asset.PackageName);
		TArray<FString> Files;
		const FString DiskDirectory = FPaths::GetPath(Placeholder);
		IFileManager::Get().FindFilesRecursive(Files, *DiskDirectory, TEXT("*.uasset"), true, false);
		IFileManager::Get().FindFilesRecursive(Files, *DiskDirectory, TEXT("*.umap"), true, false, false);
		for (const FString& Filename : Files)
		{
			FString PackageName;
			if (!FPackageName::TryConvertFilenameToLongPackageName(Filename, PackageName) || !IndexedPackages.Contains(FName(*PackageName))) return true;
		}
		return false;
	}

	FString GetOwnedDirectory(const UObject* InSource)
	{
		if (const UVoxelAsset* Source = Cast<UVoxelAsset>(InSource); Source && !Source->IsA<UVoxelTemplate>())
		{
			FString Error;
			if (Source->Data.Id.IsValid() && FVoxelAssetEditing::ValidateUniqueIdentity(*Source, Error) &&
				FVoxelAssetEditing::ValidateManagedPaths(*Source, Error))
			{
				return Source->GetManagedRoot() / Source->Data.Id.ToString(EGuidFormats::Digits);
			}
		}
		else if (const UCharacterAsset* Character = Cast<UCharacterAsset>(InSource); Character && !Character->IsA<UCharacterTemplate>())
		{
			return Character->GetManagedDirectory();
		}
		else if (const UObjectAsset* Object = Cast<UObjectAsset>(InSource); Object && !Object->IsA<UObjectTemplate>())
		{
			return Object->GetManagedDirectory();
		}
		return FString();
	}

	void AddOwnedAssetsToDelete(const TArray<UObject*>& InObjects, TSet<UObject*>& OutObjects)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TSet<FName> SelectedPackages;
		for (const UObject* Object : InObjects)
		{
			if (Object) SelectedPackages.Add(Object->GetOutermost()->GetFName());
		}
		for (UObject* Object : InObjects)
		{
			const FString Directory = GetOwnedDirectory(Object);
			if (Directory.IsEmpty()) continue;

			TArray<FAssetData> Assets;
			if (!FindOwnedAssets(Registry, Directory, Assets) || HasUnindexedPackages(Directory, Assets)) continue;
			PendingDirectories.Add(Object->GetOutermost()->GetName(), FPendingOwnedDirectory{Directory, Object});
			TSet<FName> OwnedPackages;
			for (const FAssetData& Asset : Assets)
			{
				OwnedPackages.Add(Asset.PackageName);
			}
			TSet<FName> Retained;
			TArray<FName> DependenciesToKeep;
			for (FName PackageName : OwnedPackages)
			{
				TArray<FName> Referencers;
				Registry.GetReferencers(PackageName, Referencers, UE::AssetRegistry::EDependencyCategory::Package);
				if (Referencers.ContainsByPredicate([&](FName Referencer)
				{
					return !SelectedPackages.Contains(Referencer) && !OwnedPackages.Contains(Referencer);
				}))
				{
					Retained.Add(PackageName);
					DependenciesToKeep.Add(PackageName);
				}
			}
			for (int32 Index = 0; Index < DependenciesToKeep.Num(); ++Index)
			{
				TArray<FName> Dependencies;
				Registry.GetDependencies(DependenciesToKeep[Index], Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
				for (FName Dependency : Dependencies)
				{
					if (OwnedPackages.Contains(Dependency) && !Retained.Contains(Dependency))
					{
						Retained.Add(Dependency);
						DependenciesToKeep.Add(Dependency);
					}
				}
			}
			for (const FAssetData& Asset : Assets)
			{
				if (Retained.Contains(Asset.PackageName))
				{
					continue;
				}
				if (UObject* Owned = Asset.GetAsset())
				{
					OutObjects.Add(Owned);
				}
			}
		}
	}

	void ValidateOwnedAssetsForDelete(const TArray<UObject*>& InObjects, FCanDeleteAssetResult& OutResult)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		for (const UObject* Object : InObjects)
		{
			const UVoxelAsset* Source = Cast<UVoxelAsset>(Object);
			if (!Source || Source->IsA<UVoxelTemplate>()) continue;
			if (!Source->Data.Id.IsValid())
			{
				OutResult.Set(false);
				UE_LOG(LogTemp, Warning, TEXT("Voxel asset deletion stopped: the source has no valid GUID: %s"), *Source->GetPathName());
				return;
			}
			FString IdentityError;
			if (!FVoxelAssetEditing::ValidateUniqueIdentity(*Source, IdentityError))
			{
				OutResult.Set(false);
				UE_LOG(LogTemp, Warning, TEXT("Voxel asset deletion stopped: %s"), *IdentityError);
				return;
			}
			if (!FVoxelAssetEditing::ValidateManagedPaths(*Source, IdentityError))
			{
				OutResult.Set(false);
				UE_LOG(LogTemp, Warning, TEXT("Voxel asset deletion stopped: %s"), *IdentityError);
				return;
			}
			const FString Directory = Source->GetManagedRoot() / Source->Data.Id.ToString(EGuidFormats::Digits);
			TArray<FAssetData> Assets;
			if (!FindOwnedAssets(Registry, Directory, Assets))
			{
				OutResult.Set(false);
				UE_LOG(LogTemp, Warning, TEXT("Voxel asset deletion stopped: owned assets could not be enumerated: %s"), *Directory);
				return;
			}
			if (HasUnindexedPackages(Directory, Assets))
			{
				OutResult.Set(false);
				UE_LOG(LogTemp, Warning, TEXT("Voxel asset deletion stopped: an owned package is not present in the asset registry: %s"), *Directory);
				return;
			}
		}
	}

	void CleanDeletedSourceDirectories(const TArray<UClass*>&)
	{
		// OnAssetsDeleted fires before ObjectTools removes the package files. Check
		// on the next tick, after that cleanup, rather than treating every source
		// package as still present during the delegate callback.
		for (const TPair<FString, FPendingOwnedDirectory>& Entry : PendingDirectories)
		{
			DirectoriesToCleanup.Add(Entry.Key, Entry.Value);
		}
		PendingDirectories.Reset();
		if (DirectoriesToCleanup.IsEmpty() || CleanupTickerHandle.IsValid()) return;
		CleanupTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
		{
			CleanupTickerHandle.Reset();
			TMap<FString, FPendingOwnedDirectory> Directories = MoveTemp(DirectoriesToCleanup);
			DirectoriesToCleanup.Reset();
			for (const TPair<FString, FPendingOwnedDirectory>& Entry : Directories)
			{
				const UObject* Owner = Entry.Value.Owner.Get();
				// DeleteSingleObject clears the asset flags before garbage collection;
				// a cancelled source remains an asset even if it was never saved.
				if ((Owner && Owner->IsAsset()) || FPackageName::DoesPackageExist(Entry.Key)) continue;
				FString Placeholder;
				if (!FPackageName::TryConvertLongPackageNameToFilename(Entry.Value.Directory / TEXT("Placeholder"), Placeholder, TEXT(".uasset"))) continue;
				TArray<FString> DirectoriesToInspect = {FPaths::GetPath(Placeholder)};
				FGuid SourceId;
				FString IconPlaceholder;
				if (Entry.Value.Directory.Contains(TEXT("/__ExternalAsset__/Voxels/")) &&
					FGuid::ParseExact(FPaths::GetCleanFilename(Entry.Value.Directory), EGuidFormats::Digits, SourceId) && SourceId.IsValid() &&
					VoxelAssetIconSource::Resolve(Entry.Value.Directory / (SourceId.ToString(EGuidFormats::Digits) + TEXT(".png")), IconPlaceholder))
				{
					DirectoriesToInspect.AddUnique(FPaths::GetPath(IconPlaceholder));
				}
				for (const FString& Directory : DirectoriesToInspect)
				{
					TArray<FString> Files;
					IFileManager::Get().FindFilesRecursive(Files, *Directory, TEXT("*"), true, false);
					bool bOnlyOwnedIconSources = Files.IsEmpty() || Entry.Value.Directory.Contains(TEXT("/__ExternalAsset__/Voxels/"));
					for (const FString& File : Files)
					{
						FGuid FileId;
						if (FPaths::GetPath(File) != Directory || !FPaths::GetExtension(File).Equals(TEXT("png"), ESearchCase::IgnoreCase) ||
							!FGuid::ParseExact(FPaths::GetBaseFilename(File), EGuidFormats::Digits, FileId) || !FileId.IsValid())
						{
							bOnlyOwnedIconSources = false;
							break;
						}
					}
					if (bOnlyOwnedIconSources)
					{
						for (const FString& File : Files) IFileManager::Get().Delete(*File, false, true);
						IFileManager::Get().DeleteDirectory(*Directory, false, false);
					}
				}
			}
			return false;
		}));
	}
}

FVoxelAssetActions::FVoxelAssetActions()
{
}

FVoxelAssetActions::~FVoxelAssetActions()
{
}

FText FVoxelAssetActions::GetName() const
{
	return UVoxelAsset::StaticClass()->GetDisplayNameText();
}

FColor FVoxelAssetActions::GetTypeColor() const
{
	return FColor(58, 146, 202);
}

UClass* FVoxelAssetActions::GetSupportedClass() const
{
	return UVoxelAsset::StaticClass();
}

uint32 FVoxelAssetActions::GetCategories()
{
	return FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().FindAdvancedAssetCategory(TEXT("WHFramework"));
}

void FVoxelAssetActions::OpenAssetEditor(const TArray<UObject*>& InAssets, TSharedPtr<IToolkitHost> InHost)
{
	for (UObject* Object : InAssets)
	{
		if (UVoxelAsset* Content = Cast<UVoxelAsset>(Object))
		{
			const TSharedRef<FVoxelAssetToolkit> Toolkit = MakeShared<FVoxelAssetToolkit>();
			Toolkit->Init(InHost ? EToolkitMode::WorldCentric : EToolkitMode::Standalone, InHost, Content, CreateVoxelAssetAIExtension(Content, Toolkit));
		}
	}
}

void RegisterVoxelAssetEditor()
{
	using namespace VoxelAssetEditorRegistration;
	if (IsRunningCommandlet() || Actions)
	{
		return;
	}
	FVoxelAssetCommands::Register();
	if (UToolsetRegistry::IsAvailable()) RegisterToolset();
	else ToolsetRegistrationHandle = FCoreDelegates::OnAllModuleLoadingPhasesComplete.AddStatic(&RegisterToolset);
	UThumbnailManager::Get().RegisterCustomRenderer(UVoxelAsset::StaticClass(), UVoxelAssetThumbnailRenderer::StaticClass());
	ExtraDeleteHandle = FEditorDelegates::OnAddExtraObjectsToDelete.AddStatic(&AddOwnedAssetsToDelete);
	CanDeleteHandle = FEditorDelegates::OnAssetsCanDelete.AddStatic(&ValidateOwnedAssetsForDelete);
	AssetsDeletedHandle = FEditorDelegates::OnAssetsDeleted.AddStatic(&CleanDeletedSourceDirectories);
	Actions = MakeShared<FVoxelAssetActions>();
	FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().RegisterAssetTypeActions(Actions.ToSharedRef());
	MenuHandle = UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateLambda([]
	{
		FToolMenuOwnerScoped Owner(TEXT("VoxelAssetEditor"));
		UToolMenu* AssetMenu = UToolMenus::Get()->ExtendMenu(TEXT("ContentBrowser.AssetContextMenu.VoxelAsset"));
		AssetMenu->FindOrAddSection(TEXT("GetAssetActions")).AddDynamicEntry(TEXT("VoxelTemplateActions"),
			FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& Assets)
			{
				const auto* Selection = UContentBrowserAssetContextMenuContext::FindContextWithAssets(Assets);
				if (!Selection || Selection->SelectedAssets.Num() != 1) return;
				const FAssetData Source = Selection->SelectedAssets[0];
				if (Source.AssetClassPath == UVoxelTemplate::StaticClass()->GetClassPathName()) return;
				Assets.AddMenuEntry(TEXT("CreateVoxelTemplate"), LOCTEXT("Template", "Create Template…"),
					LOCTEXT("TemplateHelp", "Use this saved voxel source as the model for a reusable template."),
					FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Source]
					{
						if (UVoxelAsset* Asset = Cast<UVoxelAsset>(Source.GetAsset()))
						{
							FString Message;
							if (Asset->GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(Asset->GetOutermost()->GetName()))
							{
								FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("SaveTemplateSource", "Save the voxel source before creating a template."));
								return;
							}
							FVoxelTemplateCreation::CreateWithDialog(*Asset, Message);
						}
					})));
			}));
	}));
}

void UnregisterVoxelAssetEditor()
{
	using namespace VoxelAssetEditorRegistration;
	if (IsRunningCommandlet())
	{
		return;
	}
	UToolMenus::UnRegisterStartupCallback(MenuHandle);
	FCoreDelegates::OnAllModuleLoadingPhasesComplete.Remove(ToolsetRegistrationHandle);
	if (UToolsetRegistry::IsAvailable()) UToolsetRegistry::UnregisterToolsetClass(UVoxelAssetEditorToolset::StaticClass());
	UToolMenus::UnregisterOwner(TEXT("VoxelAssetEditor"));
	if (UObjectInitialized())
	{
		UThumbnailManager::Get().UnregisterCustomRenderer(UVoxelAsset::StaticClass());
	}
	FEditorDelegates::OnAddExtraObjectsToDelete.Remove(ExtraDeleteHandle);
	FEditorDelegates::OnAssetsCanDelete.Remove(CanDeleteHandle);
	FEditorDelegates::OnAssetsDeleted.Remove(AssetsDeletedHandle);
	if (CleanupTickerHandle.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(CleanupTickerHandle);
	CleanupTickerHandle.Reset();
	PendingDirectories.Reset();
	DirectoriesToCleanup.Reset();
	PendingDirectories.Reset();
	if (Actions && FModuleManager::Get().IsModuleLoaded(TEXT("AssetTools")))
	{
		FModuleManager::GetModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().UnregisterAssetTypeActions(Actions.ToSharedRef());
	}
	Actions.Reset();
	FVoxelAssetCommands::Unregister();
}

#undef LOCTEXT_NAMESPACE
