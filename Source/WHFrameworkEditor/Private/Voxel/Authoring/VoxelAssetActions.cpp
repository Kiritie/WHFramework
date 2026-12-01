#include "Voxel/Authoring/VoxelAssetActions.h"

#include "AssetToolsModule.h"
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
#include "Voxel/Authoring/VoxelAssetFactory.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Voxel/Authoring/VoxelAssetThumbnailRenderer.h"
#include "VoxelAssetIconSource.h"
#include "Voxel/Authoring/SVoxelAssetAI.h"
#include "Voxel/Authoring/SVoxelAssetPreset.h"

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
		TWeakObjectPtr<UVoxelAsset> Owner;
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

	void AddOwnedAssetsToDelete(const TArray<UObject*>& InObjects, TSet<UObject*>& OutObjects)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		for (UObject* Object : InObjects)
		{
			UVoxelAsset* Source = Cast<UVoxelAsset>(Object);
			if (!Source || !Source->Data.Id.IsValid())
			{
				continue;
			}
			FString Error;
			if (!FVoxelAssetEditing::ValidateUniqueIdentity(*Source, Error) || !FVoxelAssetEditing::ValidateManagedPaths(*Source, Error))
			{
				continue;
			}
			const FString Directory = Source->GetManagedRoot() / Source->Data.Id.ToString(EGuidFormats::Digits);
			PendingDirectories.Add(Source->GetOutermost()->GetName(), FPendingOwnedDirectory{Directory, Source});
			// The delete dialog must include packages that have not yet been discovered
			// by the registry's background scan, not just assets already in memory.
			TArray<FAssetData> Assets;
			FindOwnedAssets(Registry, Directory, Assets);
			for (const FAssetData& Asset : Assets)
			{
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
			if (!Source) continue;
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
			for (const FAssetData& Asset : Assets)
			{
				if (!Asset.GetAsset())
				{
					OutResult.Set(false);
					UE_LOG(LogTemp, Warning, TEXT("Voxel asset deletion stopped: an owned asset could not be loaded: %s"), *Asset.GetObjectPathString());
					return;
				}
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
				const UVoxelAsset* Owner = Entry.Value.Owner.Get();
				// DeleteSingleObject clears the asset flags before garbage collection;
				// a cancelled source remains an asset even if it was never saved.
				if ((Owner && Owner->IsAsset()) || FPackageName::DoesPackageExist(Entry.Key)) continue;
				FString Placeholder;
				if (!FPackageName::TryConvertLongPackageNameToFilename(Entry.Value.Directory / TEXT("Placeholder"), Placeholder, TEXT(".uasset"))) continue;
				TArray<FString> DirectoriesToInspect = {FPaths::GetPath(Placeholder)};
				FGuid SourceId;
				FString IconPlaceholder;
				if (FGuid::ParseExact(FPaths::GetCleanFilename(Entry.Value.Directory), EGuidFormats::Digits, SourceId) && SourceId.IsValid() &&
					VoxelAssetIconSource::Resolve(Entry.Value.Directory / (SourceId.ToString(EGuidFormats::Digits) + TEXT(".png")), IconPlaceholder))
				{
					DirectoriesToInspect.AddUnique(FPaths::GetPath(IconPlaceholder));
				}
				for (const FString& Directory : DirectoriesToInspect)
				{
					TArray<FString> Files;
					IFileManager::Get().FindFilesRecursive(Files, *Directory, TEXT("*"), true, false);
					bool bOnlyOwnedIconSources = true;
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
			const TWeakPtr<FVoxelAssetToolkit> WeakToolkit = Toolkit;
			const FSimpleDelegate Refresh = FSimpleDelegate::CreateLambda([WeakToolkit]()
			{
				if (const TSharedPtr<FVoxelAssetToolkit> Editor = WeakToolkit.Pin()) Editor->SourceChanged();
			});
			const FOnVoxelCandidatePreview PresetPreview = FOnVoxelCandidatePreview::CreateLambda([WeakToolkit](const FVoxelAssetData* Candidate)
			{
				if (const TSharedPtr<FVoxelAssetToolkit> Editor = WeakToolkit.Pin())
				{
					if (Candidate) Editor->PreviewCandidate(*Candidate, TEXT("Preset"));
					else Editor->ClearCandidateIfOwnedBy(TEXT("Preset"));
				}
			});
			const FCanExecuteAction CanEdit = FCanExecuteAction::CreateLambda([WeakToolkit]()
			{
				const TSharedPtr<FVoxelAssetToolkit> Editor = WeakToolkit.Pin();
				return Editor.IsValid() && Editor->CanEditSettings();
			});
			Toolkit->Init(InHost ? EToolkitMode::WorldCentric : EToolkitMode::Standalone, InHost, Content,
				SNew(SVoxelAssetPreset).Asset(Content).OnSourceChanged(Refresh).OnPreviewPreset(PresetPreview).CanEditAsset(CanEdit), CreateVoxelAssetAIExtension(Content, Toolkit));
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
		UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		FToolMenuSection& Section = Menu->FindOrAddSection(TEXT("VoxelAsset"));
		Section.AddMenuEntry(TEXT("CreateVoxelAsset"), LOCTEXT("Create", "Create Voxel Asset"), LOCTEXT("CreateHelp", "Create an editable voxel source asset."), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([]
		{
			UVoxelAssetFactory* Factory = NewObject<UVoxelAssetFactory>();
			FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().CreateAssetWithDialog(UVoxelAsset::StaticClass(), Factory, TEXT("VoxelAssetEditor"));
		})));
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
