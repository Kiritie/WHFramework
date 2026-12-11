#include "VoxelAssetBuildCommit.h"
#include "VoxelAssetIconSource.h"
#include "Common/Asset/AssetBuildCleanup.h"
#include "Asset/Creator/AssetBuildFiles.h"
#include "Misc/ScopeExit.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetDeleteModel.h"
#include "AutoReimport/AutoReimportManager.h"
#include "Editor.h"
#include "Editor/UnrealEdEngine.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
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
}

bool FVoxelAssetBuildCommit::RecoverRetired(UVoxelAsset& Source, FString& OutError)
{
	return FAssetBuildCleanup::Recover(Source, Source.LastBuild,
		Source.GetManagedRoot() / Source.Data.Id.ToString(EGuidFormats::Digits), Source.Data.Id, OutError);
}

bool FVoxelAssetBuildCommit::CleanupBuildOutputs(UVoxelAsset& Source, FString& OutWarning)
{
	return FAssetBuildCleanup::Cleanup(Source, Source.LastBuild,
		Source.GetManagedRoot() / Source.Data.Id.ToString(EGuidFormats::Digits), Source.Data.Id, FString(), OutWarning);
}

bool FVoxelAssetBuildCommit::CleanupStaged(UVoxelAsset& Source, const FVoxelAssetBuild& Staged, const FVoxelAssetBuild& Committed, FString& OutWarning)
{
	OutWarning.Reset();
	if (!IsInGameThread() || !GEditor || !Staged.bSaved || !Committed.bSaved || Staged.Id != Committed.Id ||
		Staged.SourceId != Source.Data.Id || Committed.SourceId != Source.Data.Id)
	{
		OutWarning = TEXT("Staging cleanup requires the completed source and build identities.");
		return false;
	}
	const FString ManagedDirectory = Source.GetManagedRoot() / Source.Data.Id.ToString(EGuidFormats::Digits);
	// Keep verified, superseded packages eligible for a later cleanup if the
	// editor cannot remove them now. Never rediscover them by filename alone.
	TArray<FVoxelAssetProduct> Verified;
	ON_SCOPE_EXIT
	{
		if (!Verified.IsEmpty() && Source.LastBuild.Id == Committed.Id && Source.LastBuild.IsSavedFor(Source.Data.Id) &&
			!Source.GetOutermost()->IsDirty())
		{
			FVoxelAssetBuild PendingBuild = Source.LastBuild;
			for (const FVoxelAssetProduct& Product : Verified)
			{
				if (FPackageName::DoesPackageExist(Product.Asset.GetLongPackageName()) &&
					!PendingBuild.RetiredProducts.ContainsByPredicate([&Product](const auto& Entry) { return Entry.Asset == Product.Asset; }))
				{
					FVoxelAssetProduct& Pending = PendingBuild.RetiredProducts.Add_GetRef(Product);
					Pending.bStagedReplacement = true;
				}
			}
			if (PendingBuild.RetiredProducts.Num() != Source.LastBuild.RetiredProducts.Num())
			{
				FString Error;
				if (!FAssetBuildFiles::SaveManifest(Source, Source.LastBuild, PendingBuild, Error))
				{
					UE_LOG(LogTemp, Warning, TEXT("Could not record staged packages for retry: %s"), *Error);
				}
			}
		}
	};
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
		Verified.Add(Product);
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
			VoxelAssetIconSource::ResolveExisting(RelativeSource, Filename) &&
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
