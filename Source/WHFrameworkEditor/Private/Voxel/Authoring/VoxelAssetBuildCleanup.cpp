#include "VoxelAssetBuildCommit.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetDeleteModel.h"
#include "AutoReimport/AutoReimportManager.h"
#include "Editor.h"
#include "Editor/UnrealEdEngine.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UnrealEdGlobals.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace
{
	bool HasAnyPackageFile(const FString& InAssetFilename)
	{
		if (IFileManager::Get().FileExists(*InAssetFilename)) return true;
		for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
		{
			if (IFileManager::Get().FileExists(*FPaths::ChangeExtension(InAssetFilename, Extension))) return true;
		}
		return false;
	}

	FString RetiredCleanupJournal(const UVoxelAsset& Source)
	{
		return FPaths::ProjectSavedDir() / TEXT("Voxels") / Source.Data.Id.ToString(EGuidFormats::Digits) / TEXT("RetiredCleanup.json");
	}

	bool WriteRetiredCleanupJournal(const UVoxelAsset& Source, FString& OutError)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("state"), TEXT("Pending"));
		Root->SetStringField(TEXT("source"), Source.GetPathName());
		Root->SetStringField(TEXT("sourceId"), Source.Data.Id.ToString(EGuidFormats::Digits));
		Root->SetStringField(TEXT("buildId"), Source.LastBuild.Id.ToString(EGuidFormats::Digits));
		Root->SetStringField(TEXT("sourceHash"), Source.LastBuild.SourceHash);
		TArray<TSharedPtr<FJsonValue>> Products;
		for (const FVoxelAssetProduct& Product : Source.LastBuild.RetiredProducts)
		{
			TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("sourceId"), Product.Source.ToString(EGuidFormats::Digits));
			Entry->SetStringField(TEXT("kind"), Product.Kind.ToString());
			Entry->SetStringField(TEXT("asset"), Product.Asset.ToString());
			Entry->SetStringField(TEXT("hash"), Product.PackageHash);
			Products.Add(MakeShared<FJsonValueObject>(Entry));
		}
		Root->SetArrayField(TEXT("products"), Products);
		FString Json;
		if (!FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json)))
		{
			OutError = TEXT("Could not encode the retired-product recovery journal.");
			return false;
		}
		return FVoxelEditorAssetIO::SaveTextAtomically(Json, RetiredCleanupJournal(Source), OutError);
	}

	bool RecoverRetiredCleanupJournal(UVoxelAsset& Source, FString& OutError)
	{
		const FString Filename = RetiredCleanupJournal(Source);
		if (!IFileManager::Get().FileExists(*Filename)) return true;
		FString Json, State, Owner, SourceId, BuildId, SourceHash;
		TSharedPtr<FJsonObject> Root;
		const TArray<TSharedPtr<FJsonValue>>* Products = nullptr;
		const int64 Size = IFileManager::Get().FileSize(*Filename);
		if (Size <= 0 || Size > 16 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Filename) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid() ||
			!Root->TryGetStringField(TEXT("state"), State) || State != TEXT("Pending") ||
			!Root->TryGetStringField(TEXT("source"), Owner) || Owner != Source.GetPathName() ||
			!Root->TryGetStringField(TEXT("sourceId"), SourceId) || SourceId != Source.Data.Id.ToString(EGuidFormats::Digits) ||
			!Root->TryGetStringField(TEXT("buildId"), BuildId) || BuildId != Source.LastBuild.Id.ToString(EGuidFormats::Digits) ||
			!Root->TryGetStringField(TEXT("sourceHash"), SourceHash) || SourceHash != Source.LastBuild.SourceHash ||
			!Root->TryGetArrayField(TEXT("products"), Products))
		{
			OutError = TEXT("Retired-product recovery journal is invalid or belongs to a different build: ") + Filename;
			return false;
		}
		TArray<FVoxelAssetProduct> Restored = Source.LastBuild.RetiredProducts;
		for (const TSharedPtr<FJsonValue>& Value : *Products)
		{
			const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
			FString Id, Kind, Asset, Hash;
			FVoxelAssetProduct Product;
			if (!Entry || !Entry->TryGetStringField(TEXT("sourceId"), Id) || !FGuid::ParseExact(Id, EGuidFormats::Digits, Product.Source) ||
				!Entry->TryGetStringField(TEXT("kind"), Kind) || !Entry->TryGetStringField(TEXT("asset"), Asset) ||
				!Entry->TryGetStringField(TEXT("hash"), Hash))
			{
				OutError = TEXT("Retired-product recovery journal contains an invalid product: ") + Filename;
				return false;
			}
			Product.Kind = FName(*Kind);
			Product.Asset = FSoftObjectPath(Asset);
			Product.PackageHash = Hash;
			const FVoxelAssetProduct* Existing = Restored.FindByPredicate([&](const FVoxelAssetProduct& Item) { return Item.Asset == Product.Asset; });
			if (Existing && (Existing->Source != Product.Source || Existing->Kind != Product.Kind || Existing->PackageHash != Product.PackageHash))
			{
				OutError = TEXT("Retired-product recovery conflicts with the current manifest: ") + Asset;
				return false;
			}
			if (!Existing) Restored.Add(MoveTemp(Product));
		}
		if (Restored.Num() != Source.LastBuild.RetiredProducts.Num())
		{
			const TArray<FVoxelAssetProduct> Original = Source.LastBuild.RetiredProducts;
			Source.Modify();
			Source.LastBuild.RetiredProducts = MoveTemp(Restored);
			Source.MarkPackageDirty();
			if (!FVoxelEditorAssetIO::Save(&Source, OutError))
			{
				Source.LastBuild.RetiredProducts = Original;
				Source.MarkPackageDirty();
				return false;
			}
		}
		if (!IFileManager::Get().Delete(*Filename, false, false, true))
		{
			OutError = TEXT("Could not remove the recovered retired-product journal: ") + Filename;
			return false;
		}
		return true;
	}
}

bool FVoxelAssetBuildCommit::RecoverRetired(UVoxelAsset& Source, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || !Source.Data.Id.IsValid() || Source.GetOutermost()->IsDirty())
	{
		OutError = TEXT("A clean source with a valid identity is required for retired-product recovery.");
		return false;
	}
	return RecoverRetiredCleanupJournal(Source, OutError);
}

bool FVoxelAssetBuildCommit::CleanupRetired(UVoxelAsset& Source, FString& OutWarning)
{
	OutWarning.Reset();
	if (Source.LastBuild.RetiredProducts.IsEmpty() && !IFileManager::Get().FileExists(*RetiredCleanupJournal(Source))) return true;
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	if (!IsInGameThread() || !GEditor || Source.GetOutermost()->IsDirty() || Registry.IsLoadingAssets())
	{
		OutWarning = TEXT("Retired products remain: the source or asset registry is not ready.");
		return false;
	}
	if (!RecoverRetired(Source, OutWarning)) return false;
	if (Source.LastBuild.RetiredProducts.IsEmpty()) return true;
	const FString Directory = Source.GetManagedRoot() / Source.Data.Id.ToString(EGuidFormats::Digits);
	TMap<FName, FVoxelAssetProduct> Candidates;
	TSet<FSoftObjectPath> Missing;
	TArray<FString> Files;
	TArray<FString> RemainingReasons;
	for (const FVoxelAssetProduct& Product : Source.LastBuild.RetiredProducts)
	{
		const FString Package = Product.Asset.GetLongPackageName();
		FGuid Id;
		FString Filename;
		if (Source.LastBuild.Products.ContainsByPredicate([&Product](const FVoxelAssetProduct& Active) { return Active.Asset == Product.Asset; }))
		{
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": still present in the current build"));
			continue;
		}
		if (Product.PackageHash.IsEmpty() || !Product.Asset.GetSubPathString().IsEmpty() || FPaths::GetPath(Package) != Directory ||
			!FGuid::ParseExact(FPackageName::GetLongPackageAssetName(Package), EGuidFormats::Digits, Id) ||
			!Id.IsValid() ||
			Product.Asset.GetAssetName() != FPackageName::GetLongPackageAssetName(Package) ||
			!FPackageName::TryConvertLongPackageNameToFilename(Package, Filename, FPackageName::GetAssetPackageExtension()))
		{
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": invalid managed build identity"));
			continue;
		}
		if (!FPackageName::DoesPackageExist(Package) && !HasAnyPackageFile(Filename) && !FindPackage(nullptr, *Package))
		{
			Missing.Add(Product.Asset);
			continue;
		}
		if (Product.PackageHash != FVoxelAssetBaker::PackageHash(Package))
		{
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": package changed or cannot be read"));
			continue;
		}
		Candidates.Add(FName(*Package), Product);
		Files.Add(Filename);
	}
	FString SourceFile;
	if (FPackageName::TryConvertLongPackageNameToFilename(Source.GetOutermost()->GetName(), SourceFile, FPackageName::GetAssetPackageExtension())) Files.Add(SourceFile);
	Registry.ScanModifiedAssetFiles(Files);
	bool bChanged;
	do
	{
		bChanged = false;
		for (auto It = Candidates.CreateIterator(); It; ++It)
		{
			TArray<FAssetData> Assets;
			TArray<FName> Referencers;
			Registry.GetReferencers(It.Key(), Referencers);
			if (!Registry.GetAssetsByPackageName(It.Key(), Assets) || Assets.IsEmpty() || Referencers.ContainsByPredicate([&](FName Name)
			{
				return Name != Source.GetOutermost()->GetFName() && !Candidates.Contains(Name);
			}))
			{
				RemainingReasons.Add(It.Key().ToString() + TEXT(": referenced or absent from the asset registry"));
				It.RemoveCurrent();
				bChanged = true;
			}
		}
	} while (bChanged);
	if (Candidates.IsEmpty() && Missing.IsEmpty())
	{
		OutWarning = TEXT("Retired products remain:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	TArray<UObject*> Objects;
	for (const auto& Entry : Candidates)
	{
		UObject* Object = Entry.Value.Asset.TryLoad();
		if (!Object || Object->GetOutermost()->IsDirty())
		{
			OutWarning = TEXT("Retired product is unavailable or dirty: ") + Entry.Value.Asset.ToString();
			return false;
		}
		Objects.Add(Object);
	}
	const TArray<FVoxelAssetProduct> Original = Source.LastBuild.RetiredProducts;
	if (!WriteRetiredCleanupJournal(Source, OutWarning)) return false;
	Source.Modify();
	Source.LastBuild.RetiredProducts.RemoveAll([&](const FVoxelAssetProduct& Product)
	{
		return Missing.Contains(Product.Asset) || Candidates.Contains(FName(*Product.Asset.GetLongPackageName()));
	});
	Source.MarkPackageDirty();
	FString Error;
	if (!FVoxelEditorAssetIO::Save(&Source, Error))
	{
		Source.LastBuild.RetiredProducts = Original;
		Source.MarkPackageDirty();
		OutWarning = TEXT("Could not save retired-product cleanup: ") + Error;
		return false;
	}
	Registry.ScanModifiedAssetFiles({SourceFile});
	if (Objects.IsEmpty())
	{
		if (!IFileManager::Get().Delete(*RetiredCleanupJournal(Source), false, false, true))
		{
			OutWarning = TEXT("Could not remove the completed retired-product journal.");
			return false;
		}
		if (Source.LastBuild.RetiredProducts.IsEmpty()) return true;
		OutWarning = TEXT("Retired products remain:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	FCanDeleteAssetResult CanDelete;
	FEditorDelegates::OnAssetsCanDelete.Broadcast(Objects, CanDelete);
	FOnPreDestructiveAssetActionArgs PreDelete(Objects, EDestructiveAssetActions::AssetDelete);
	if (CanDelete.Get()) FEditorDelegates::OnPreDestructiveAssetActionWithArgs.Broadcast(PreDelete);
	if (CanDelete.Get() && PreDelete.Result.bSuccess)
	{
		FEditorDelegates::OnAssetsPreDelete.Broadcast(Objects);
		FAssetDeleteModel DeleteModel(Objects);
		while (DeleteModel.GetState() != FAssetDeleteModel::Finished) DeleteModel.Tick(0.0f);
		if (!DeleteModel.IsAnythingReferencedInMemoryByUndo() && DeleteModel.CanDelete()) DeleteModel.DoDelete();
	}
	for (const FVoxelAssetProduct& Product : Original)
	{
		if (Candidates.Contains(FName(*Product.Asset.GetLongPackageName())) && FPackageName::DoesPackageExist(Product.Asset.GetLongPackageName()))
		{
			Source.LastBuild.RetiredProducts.Add(Product);
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": editor deletion did not complete"));
		}
	}
	if (!Source.LastBuild.RetiredProducts.IsEmpty())
	{
		Source.MarkPackageDirty();
		if (!FVoxelEditorAssetIO::Save(&Source, Error)) OutWarning = TEXT("Could not save remaining retired products: ") + Error + TEXT("\n") + FString::Join(RemainingReasons, TEXT("\n"));
		else if (!IFileManager::Get().Delete(*RetiredCleanupJournal(Source), false, false, true)) OutWarning = TEXT("Could not remove the completed retired-product journal.");
		else OutWarning = TEXT("Retired products were retained for a later build:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	if (!IFileManager::Get().Delete(*RetiredCleanupJournal(Source), false, false, true))
	{
		OutWarning = TEXT("Could not remove the completed retired-product journal.");
		return false;
	}
	return true;
}

bool FVoxelAssetBuildCommit::CleanupStaged(const UVoxelAsset& Source, const FVoxelAssetBuild& Staged, const FVoxelAssetBuild& Committed, FString& OutWarning)
{
	OutWarning.Reset();
	if (!IsInGameThread() || !GEditor || !Staged.bSaved || !Committed.bSaved || Staged.Id != Committed.Id ||
		Staged.SourceId != Source.Data.Id || Committed.SourceId != Source.Data.Id)
	{
		OutWarning = TEXT("Staging cleanup requires the completed source and build identities.");
		return false;
	}
	const FString ManagedDirectory = Source.GetManagedRoot() / Source.Data.Id.ToString(EGuidFormats::Digits);
	TArray<UObject*> Objects;
	TSet<FName> CandidatePackages;
	TArray<FString> FilesToScan;
	for (const FVoxelAssetProduct& Product : Staged.Products)
	{
		const FVoxelAssetProduct* Result = Committed.FindProduct(Product.Source, Product.Kind);
		if (!Result || Product.PackageHash.IsEmpty() || Product.Asset == Result->Asset) continue;
		const FString PackageName = Product.Asset.GetLongPackageName();
		const FString AssetName = FPackageName::GetLongPackageAssetName(PackageName);
		FGuid Id;
		FString Filename;
		if (FPaths::GetPath(PackageName) != ManagedDirectory || !FGuid::ParseExact(AssetName, EGuidFormats::Digits, Id) || !Id.IsValid() ||
			Product.Asset.GetAssetName() != AssetName || !Product.Asset.GetSubPathString().IsEmpty() ||
			Product.PackageHash != FVoxelAssetBaker::PackageHash(PackageName) ||
			!FPackageName::TryConvertLongPackageNameToFilename(PackageName, Filename, FPackageName::GetAssetPackageExtension()))
		{
			OutWarning = TEXT("A staged product changed or is outside the managed directory; cleanup was skipped.");
			return false;
		}
		UObject* Object = Product.Asset.TryLoad();
		if (!Object || Object->GetOutermost()->IsDirty())
		{
			OutWarning = TEXT("A staged product is unavailable or has unsaved changes; cleanup was skipped.");
			return false;
		}
		Objects.AddUnique(Object);
		CandidatePackages.Add(FName(*PackageName));
		FilesToScan.Add(Filename);
	}
	if (Objects.IsEmpty()) return true;
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	if (Registry.IsLoadingAssets())
	{
		OutWarning = TEXT("Asset discovery is still running; staging cleanup was skipped.");
		return false;
	}
	for (const FVoxelAssetProduct& Product : Committed.Products)
	{
		FString Filename;
		if (!Product.PackageHash.IsEmpty() && FPackageName::TryConvertLongPackageNameToFilename(Product.Asset.GetLongPackageName(), Filename, FPackageName::GetAssetPackageExtension()))
		{
			FilesToScan.AddUnique(Filename);
		}
	}
	FString SourceFilename;
	if (FPackageName::TryConvertLongPackageNameToFilename(Source.GetOutermost()->GetName(), SourceFilename, FPackageName::GetAssetPackageExtension()))
	{
		FilesToScan.AddUnique(SourceFilename);
	}
	Registry.ScanModifiedAssetFiles(FilesToScan);
	for (const FName& PackageName : CandidatePackages)
	{
		TArray<FAssetData> RegisteredAssets;
		TArray<FName> Referencers;
		if (!Registry.GetAssetsByPackageName(PackageName, RegisteredAssets) || RegisteredAssets.IsEmpty())
		{
			OutWarning = TEXT("A staged package is not indexed; cleanup was skipped.");
			return false;
		}
		// A package with no dependency node has no recorded referencers.
		Registry.GetReferencers(PackageName, Referencers);
		if (Referencers.ContainsByPredicate([&CandidatePackages](FName Referencer) { return !CandidatePackages.Contains(Referencer); }))
		{
			OutWarning = TEXT("A staged product may still be referenced; cleanup was skipped.");
			return false;
		}
	}
	FCanDeleteAssetResult CanDelete;
	FEditorDelegates::OnAssetsCanDelete.Broadcast(Objects, CanDelete);
	if (!CanDelete.Get())
	{
		OutWarning = TEXT("An editor subsystem prevented staging cleanup.");
		return false;
	}
	FOnPreDestructiveAssetActionArgs PreDelete(Objects, EDestructiveAssetActions::AssetDelete);
	FEditorDelegates::OnPreDestructiveAssetActionWithArgs.Broadcast(PreDelete);
	if (!PreDelete.Result.bSuccess)
	{
		OutWarning = TEXT("An editor subsystem prevented staging cleanup.");
		return false;
	}
	FEditorDelegates::OnAssetsPreDelete.Broadcast(Objects);
	FAssetDeleteModel DeleteModel(Objects);
	while (DeleteModel.GetState() != FAssetDeleteModel::Finished)
	{
		DeleteModel.Tick(0.0f);
	}
	FString UnusedIconSource;
	if (Staged.SourceFiles.Num() == 1 && !Committed.SourceFiles.Contains(Staged.SourceFiles[0]))
	{
		const FString& RelativeSource = Staged.SourceFiles[0];
		const FString* ExpectedHash = Staged.SourceHashes.Find(RelativeSource);
		FString Filename;
		if (ExpectedHash && FPaths::GetPath(RelativeSource) == ManagedDirectory &&
			FPaths::GetExtension(RelativeSource).Equals(TEXT("png"), ESearchCase::IgnoreCase) &&
			FPackageName::TryConvertLongPackageNameToFilename(FPaths::ChangeExtension(RelativeSource, TEXT("")), Filename, TEXT(".png")) &&
			FVoxelAssetBaker::FileHash(Filename) == *ExpectedHash && !IFileManager::Get().IsReadOnly(*Filename))
		{
			for (const TPair<FString, int32>& Entry : DeleteModel.GetPendingDeletedSourceFileCounts())
			{
				if (Entry.Value == 0 && FPaths::IsSamePath(Entry.Key, Filename))
				{
					UnusedIconSource = Filename;
					break;
				}
			}
		}
	}
	// Deleting assets held by the undo buffer can invalidate previous edits.
	// Leave them alone rather than clearing or changing the user's history.
	if (DeleteModel.IsAnythingReferencedInMemoryByUndo() || !DeleteModel.CanDelete() ||
		!DeleteModel.DoDelete() || DeleteModel.GetDeletedObjectCount() != Objects.Num())
	{
		OutWarning = TEXT("Some staged products remain because the editor could not safely delete them.");
		return false;
	}
	if (!UnusedIconSource.IsEmpty() && GUnrealEd && GUnrealEd->AutoReimportManager)
	{
		const FString* ExpectedHash = Staged.SourceHashes.Find(Staged.SourceFiles[0]);
		if (!ExpectedHash || FVoxelAssetBaker::FileHash(UnusedIconSource) != *ExpectedHash)
		{
			OutWarning = TEXT("The staged icon source changed during cleanup and was kept.");
			return false;
		}
		GUnrealEd->AutoReimportManager->IgnoreDeletedFile(UnusedIconSource);
		if (!IFileManager::Get().Delete(*UnusedIconSource, false, false, true))
		{
			OutWarning = TEXT("The staged icon source could not be removed.");
			return false;
		}
	}
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetBuildCleanupIdentityTest, "WHFramework.VoxelAsset.Build.CleanupIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetBuildCleanupIdentityTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(GetTransientPackage()));
	Source->Data.Id = FGuid::NewGuid();
	FVoxelAssetBuild Staged;
	Staged.Id = FGuid::NewGuid();
	Staged.SourceId = Source->Data.Id;
	Staged.bSaved = true;
	FVoxelAssetBuild Committed = Staged;
	FString Warning;
	TestTrue(TEXT("A matching empty build has nothing to clean"), FVoxelAssetBuildCommit::CleanupStaged(*Source, Staged, Committed, Warning));
	Committed.Id = FGuid::NewGuid();
	TestFalse(TEXT("A different build cannot authorize staging deletion"), FVoxelAssetBuildCommit::CleanupStaged(*Source, Staged, Committed, Warning));
	Committed.Id = Staged.Id;
	Committed.SourceId = FGuid::NewGuid();
	TestFalse(TEXT("A different source cannot authorize staging deletion"), FVoxelAssetBuildCommit::CleanupStaged(*Source, Staged, Committed, Warning));
	return true;
}
#endif
