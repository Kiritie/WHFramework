#include "Voxel/Authoring/VoxelAssetActions.h"

#include "Asset/AssetSourceEditorToolset.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "AssetToolsModule.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterTemplate.h"
#include "Dom/JsonObject.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectTemplate.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Containers/Ticker.h"
#include "Misc/PackageName.h"
#include "Misc/FileHelper.h"
#include "Misc/AutomationTest.h"
#include "Voxel/VoxelEditorAssetIO.h"
#include "Misc/Paths.h"
#include "Misc/CoreDelegates.h"
#include "IAssetTools.h"
#include "Common/Asset/AssetBuildCleanup.h"
#include "Serialization/JsonSerializer.h"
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
	// Only source deletions observed by the editor may enter this list.
	TMap<FString, FString> DeferredOwnedDirectories;

	FString DeferredDirectoryFile()
	{
		return FPaths::ProjectSavedDir() / TEXT("AssetCleanup/DeletedSourceDirectories.tsv");
	}

	bool IsManagedGuidDirectory(const FString& SourcePackage, const FString& Directory)
	{
		if (!FPackageName::IsValidLongPackageName(SourcePackage)) return false;
		const FString Mount = TEXT("/") + FPackageName::GetPackageMountPoint(SourcePackage).ToString();
		FGuid Id;
		return FGuid::ParseExact(FPaths::GetCleanFilename(Directory), EGuidFormats::Digits, Id) && Id.IsValid() &&
			(FPaths::GetPath(Directory) == Mount / TEXT("__ExternalAsset__/Characters") ||
			 FPaths::GetPath(Directory) == Mount / TEXT("__ExternalAsset__/Objects") ||
			 FPaths::GetPath(Directory) == Mount / TEXT("__ExternalAsset__/Voxels"));
	}

	void SaveDeferredDirectories()
	{
		TArray<FString> Lines;
		for (const TPair<FString, FString>& Entry : DeferredOwnedDirectories)
			Lines.Add(Entry.Key + TEXT("\t") + Entry.Value);
		Lines.Sort();
		FString Error;
		if (!FVoxelEditorAssetIO::SaveTextAtomically(FString::Join(Lines, TEXT("\n")), DeferredDirectoryFile(), Error))
			UE_LOG(LogTemp, Warning, TEXT("Could not save deferred generated asset directory cleanup: %s"), *Error);
	}

	void LoadDeferredDirectories()
	{
		TArray<FString> Lines;
		FFileHelper::LoadFileToStringArray(Lines, *DeferredDirectoryFile());
		for (const FString& Line : Lines)
		{
			FString Source, Directory;
			if (Line.Split(TEXT("\t"), &Source, &Directory) && IsManagedGuidDirectory(Source, Directory))
				DeferredOwnedDirectories.Add(Source, Directory);
		}
	}

	bool ReclaimEmptyDirectory(IFileManager& Files, const FString& Directory)
	{
		// Nonrecursive removal refuses a nonempty directory, even if its
		// contents appeared after the previous editor/registry operation.
		return !Files.DirectoryExists(*Directory) || Files.DeleteDirectory(*Directory, false, false);
	}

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

	void FindUnreferencedOwnedAssets(IAssetRegistry& Registry, TArray<FAssetData>& Assets, const TSet<FName>& SelectedPackages)
	{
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
		Assets.RemoveAll([&Retained](const FAssetData& Asset) { return Retained.Contains(Asset.PackageName); });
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
			FindUnreferencedOwnedAssets(Registry, Assets, SelectedPackages);
			for (const FAssetData& Asset : Assets)
			{
				if (UObject* Owned = Asset.GetAsset()) OutObjects.Add(Owned);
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
		bool bNeedsCheckpoint = false;
		for (const TPair<FString, FPendingOwnedDirectory>& Entry : PendingDirectories)
		{
			DirectoriesToCleanup.Add(Entry.Key, Entry.Value);
			if (IsManagedGuidDirectory(Entry.Key, Entry.Value.Directory))
			{
				DeferredOwnedDirectories.Add(Entry.Key, Entry.Value.Directory);
				bNeedsCheckpoint = true;
			}
		}
		PendingDirectories.Reset();
		// A restart between the delete callback and the next tick must not
		// lose the directory. A still-saved or restored source cancels cleanup.
		if (bNeedsCheckpoint) SaveDeferredDirectories();
		if ((DirectoriesToCleanup.IsEmpty() && DeferredOwnedDirectories.IsEmpty()) || CleanupTickerHandle.IsValid()) return;
		CleanupTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
		{
			IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			if (Registry.IsLoadingAssets() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor) return true;
			TGuardValue<bool> UnattendedScriptGuard(GIsRunningUnattendedScript, true);
			TMap<FString, FPendingOwnedDirectory> Directories = MoveTemp(DirectoriesToCleanup);
			DirectoriesToCleanup.Reset();
			bool bDeferredChanged = false;
			for (const TPair<FString, FPendingOwnedDirectory>& Entry : Directories)
			{
				const UObject* Owner = Entry.Value.Owner.Get();
				// DeleteSingleObject clears the asset flags before garbage collection;
				// a cancelled source remains an asset even if it was never saved.
				if ((Owner && Owner->IsAsset()) || FPackageName::DoesPackageExist(Entry.Key))
				{
					bDeferredChanged |= DeferredOwnedDirectories.Remove(Entry.Key) != 0;
					continue;
				}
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
				const FString& Managed = Entry.Value.Directory;
				if (IsManagedGuidDirectory(Entry.Key, Managed) && IFileManager::Get().DirectoryExists(*FPaths::GetPath(Placeholder)))
				{
					UE_LOG(LogTemp, Display, TEXT("Generated directory cleanup deferred for %s: the directory still contains files or could not be removed (%s)."), *Entry.Key, *Managed);
					DeferredOwnedDirectories.Add(Entry.Key, Managed);
					bDeferredChanged = true;
				}
			}
			for (auto It = DeferredOwnedDirectories.CreateIterator(); It; ++It)
			{
				const FString& SourcePackage = It.Key();
				const FString SourceObject = SourcePackage + TEXT(".") + FPackageName::GetLongPackageAssetName(SourcePackage);
				const UObject* Restored = FindObject<UObject>(nullptr, *SourceObject);
				if (FPackageName::DoesPackageExist(SourcePackage) || (Restored && Restored->IsAsset()))
				{
					It.RemoveCurrent();
					bDeferredChanged = true;
					continue;
				}
				// A prior source deletion can leave a referenced product and its dependencies.
				// Recheck only that source's recorded directory after reference deletion or restart.
				TArray<FAssetData> Products;
				if (FindOwnedAssets(Registry, It.Value(), Products) && !HasUnindexedPackages(It.Value(), Products))
				{
					FindUnreferencedOwnedAssets(Registry, Products, {});
					TArray<UObject*> Objects;
					for (const FAssetData& Product : Products)
					{
						UObject* Asset = Product.GetAsset();
						if (!Asset || Asset->GetOutermost()->IsDirty()) break;
						Objects.Add(Asset);
					}
					if (Objects.Num() == Products.Num()) FAssetBuildCleanup::DeleteProducts(Objects);
				}
				FString Placeholder;
				if (FPackageName::TryConvertLongPackageNameToFilename(It.Value() / TEXT("Placeholder"), Placeholder, TEXT(".uasset")) &&
					ReclaimEmptyDirectory(IFileManager::Get(), FPaths::GetPath(Placeholder)))
				{
					UE_LOG(LogTemp, Display, TEXT("Reclaimed empty generated directory %s."), *It.Value());
					It.RemoveCurrent();
					bDeferredChanged = true;
				}
			}
			if (bDeferredChanged) SaveDeferredDirectories();
			CleanupTickerHandle.Reset();
			return false;
		}), 0.5f);
	}
}

FString UAssetSourceEditorToolset::DeleteManagedAssetSource(const FString& SourcePath)
{
	using namespace VoxelAssetEditorRegistration;

	const TSharedRef<FJsonObject> Receipt = MakeShared<FJsonObject>();
	Receipt->SetStringField(TEXT("source"), SourcePath);
	Receipt->SetBoolField(TEXT("sourceDeleted"), false);
	const auto Finish = [&Receipt](const FString& Error)
	{
		Receipt->SetBoolField(TEXT("success"), Error.IsEmpty());
		Receipt->SetStringField(TEXT("error"), Error);
		FString Json;
		FJsonSerializer::Serialize(Receipt, TJsonWriterFactory<>::Create(&Json));
		return Json;
	};

	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor || !ExtraDeleteHandle.IsValid())
	{
		return Finish(TEXT("Managed source deletion requires a ready editor with PIE and simulation stopped."));
	}
	if (!FPackageName::IsValidObjectPath(SourcePath) || !FSoftObjectPath(SourcePath).GetSubPathString().IsEmpty())
	{
		return Finish(TEXT("Provide the exact source object path, including the object name."));
	}

	TGuardValue<bool> UnattendedScriptGuard(GIsRunningUnattendedScript, true);
	const FSoftObjectPath Path(SourcePath);
	const FString SourcePackage = Path.GetLongPackageName();
	FString SourceFilename;
	if (!FPackageName::DoesPackageExist(SourcePackage, &SourceFilename))
	{
		return Finish(TEXT("The source package does not exist on disk."));
	}
	if (IFileManager::Get().IsReadOnly(*SourceFilename))
	{
		return Finish(TEXT("The source package is read-only: ") + SourcePackage);
	}
	UObject* Source = Path.TryLoad();
	if (!IsValid(Source) || !Source->IsAsset() || Source->GetOuter() != Source->GetOutermost() || FSoftObjectPath(Source) != Path)
	{
		return Finish(TEXT("The path does not identify a saved source asset. Redirectors are not accepted."));
	}
	if (Source->GetOutermost()->IsDirty())
	{
		return Finish(TEXT("The source has unsaved changes."));
	}
	const FString Directory = GetOwnedDirectory(Source);
	if (!IsManagedGuidDirectory(SourcePackage, Directory))
	{
		return Finish(TEXT("The asset has no verified Character, Object or Voxel build directory."));
	}
	Receipt->SetStringField(TEXT("managedDirectory"), Directory);
	if (FAssetCreationPlan::HasSourcePublication(Path))
	{
		return Finish(TEXT("Retire this source's publications first with DeletePublicationWithSourceSettings."));
	}

	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	if (Registry.IsLoadingAssets())
	{
		return Finish(TEXT("The asset registry is still discovering packages."));
	}

	TArray<FAssetData> Products;
	if (!FindOwnedAssets(Registry, Directory, Products) || HasUnindexedPackages(Directory, Products))
	{
		return Finish(TEXT("The managed directory contains packages that could not be verified."));
	}
	TSet<FName> ProductPackages;
	for (const FAssetData& Product : Products)
	{
		if (const UPackage* Package = FindPackage(nullptr, *Product.PackageName.ToString()); Package && Package->IsDirty())
		{
			return Finish(TEXT("A build product has unsaved changes: ") + Product.PackageName.ToString());
		}
		FString Filename;
		if (FPackageName::DoesPackageExist(Product.PackageName.ToString(), &Filename) && IFileManager::Get().IsReadOnly(*Filename))
		{
			return Finish(TEXT("A managed package is read-only: ") + Product.PackageName.ToString());
		}
		ProductPackages.Add(Product.PackageName);
	}

	TArray<FName> Referencers;
	const FName SourcePackageName(*SourcePackage);
	Registry.GetReferencers(SourcePackageName, Referencers, UE::AssetRegistry::EDependencyCategory::Package);
	TArray<TSharedPtr<FJsonValue>> BlockingPackages;
	for (const FName Referencer : Referencers)
	{
		if (Referencer != SourcePackageName && !ProductPackages.Contains(Referencer))
		{
			BlockingPackages.Add(MakeShared<FJsonValueString>(Referencer.ToString()));
		}
	}
	Receipt->SetArrayField(TEXT("blockingPackages"), BlockingPackages);
	if (!BlockingPackages.IsEmpty())
	{
		return Finish(TEXT("Other packages still reference this source."));
	}

	FindUnreferencedOwnedAssets(Registry, Products, {SourcePackageName});
	TArray<UObject*> Objects{Source};
	for (const FAssetData& Product : Products)
	{
		UObject* Asset = Product.GetAsset();
		if (!Asset || Asset->GetOutermost()->IsDirty())
		{
			return Finish(TEXT("Could not load a clean build product: ") + Product.PackageName.ToString());
		}
		Objects.Add(Asset);
	}

	TMap<FSoftObjectPath, FString> Reasons;
	FAssetBuildCleanup::DeleteProducts(Objects, &Reasons);
	const bool bSourceDeleted = !FPackageName::DoesPackageExist(SourcePackage);
	if (!bSourceDeleted) PendingDirectories.Remove(SourcePackage);
	Receipt->SetBoolField(TEXT("sourceDeleted"), bSourceDeleted);
	TArray<TSharedPtr<FJsonValue>> Deleted, Remaining;
	for (const FName PackageName : ProductPackages)
	{
		const FString Package = PackageName.ToString();
		(FPackageName::DoesPackageExist(Package) ? Remaining : Deleted).Add(MakeShared<FJsonValueString>(Package));
	}
	Receipt->SetArrayField(TEXT("deletedBuildPackages"), Deleted);
	Receipt->SetArrayField(TEXT("remainingBuildPackages"), Remaining);
	Receipt->SetNumberField(TEXT("objectsDeleted"), Deleted.Num() + (bSourceDeleted ? 1 : 0));
	if (!bSourceDeleted)
	{
		const TSharedRef<FJsonObject> Blockers = MakeShared<FJsonObject>();
		for (const auto& Reason : Reasons) Blockers->SetStringField(Reason.Key.ToString(), Reason.Value);
		Receipt->SetObjectField(TEXT("retentionReasons"), Blockers);
		return Finish(TEXT("UE kept the source. Check the retention reasons and editor log."));
	}
	return Finish(FString());
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDeferredManagedDirectoryTest, "WHFramework.Asset.Cleanup.DeferredManagedDirectory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDeferredManagedDirectoryTest::RunTest(const FString& Parameters)
{
	using namespace VoxelAssetEditorRegistration;
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TestTrue(TEXT("Source and generated directory are in the same managed mount"),
		IsManagedGuidDirectory(TEXT("/Game/Automation/OA_Test"), TEXT("/Game/__ExternalAsset__/Objects") / Id));
	TestFalse(TEXT("Reject a folder on a different mount"),
		IsManagedGuidDirectory(TEXT("/Game/Automation/OA_Test"), TEXT("/WHFramework/__ExternalAsset__/Objects") / Id));
	TestFalse(TEXT("Reject publication or temporary roots"),
		IsManagedGuidDirectory(TEXT("/Game/Automation/OA_Test"), TEXT("/Game/__ExternalAsset__/Temp") / Id));
	IFileManager& Files = IFileManager::Get();
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/DeferredManagedDirectory") / Id;
	if (!TestTrue(TEXT("Create isolated fixture"), Files.MakeDirectory(*Directory, true))) return false;
	const FString Product = Directory / TEXT("Referenced.uasset");
	TestTrue(TEXT("Create fixture product"), FFileHelper::SaveStringToFile(TEXT("fixture"), *Product));
	TestFalse(TEXT("Retain a directory with a product"), ReclaimEmptyDirectory(Files, Directory));
	TestTrue(TEXT("Product survived deferred cleanup"), Files.FileExists(*Product));
	TestTrue(TEXT("Simulate later successful product deletion"), Files.Delete(*Product, true));
	TestTrue(TEXT("Last product released, remove only the empty directory"), ReclaimEmptyDirectory(Files, Directory));
	TestTrue(TEXT("Repeated cleanup is harmless"), ReclaimEmptyDirectory(Files, Directory));
	return !HasAnyErrors();
}
#endif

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
	LoadDeferredDirectories();
	CleanDeletedSourceDirectories({});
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
	DeferredOwnedDirectories.Reset();
	if (Actions && FModuleManager::Get().IsModuleLoaded(TEXT("AssetTools")))
	{
		FModuleManager::GetModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().UnregisterAssetTypeActions(Actions.ToSharedRef());
	}
	Actions.Reset();
	FVoxelAssetCommands::Unregister();
}

#undef LOCTEXT_NAMESPACE
