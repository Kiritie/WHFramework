#include "Common/Asset/AssetNativeBuildCommit.h"

#include "Asset/Creator/AssetBuildFiles.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Common/Asset/AssetBuildFileBackup.h"
#include "Common/Asset/AssetBuildProductBatch.h"
#include "Common/Asset/AssetBuildCleanup.h"
#include "Common/Asset/ScopedGeneratedAssetTransaction.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

namespace
{
	bool IsOwnedNativeProduct(const FVoxelAssetProduct& Product, const FString& Directory)
	{
		const FString Package = Product.Asset.GetLongPackageName();
		const FString Name = FPackageName::GetLongPackageAssetName(Package);
		FGuid Id;
		return !Product.PackageHash.IsEmpty() && FPaths::GetPath(Package) == Directory &&
			FGuid::ParseExact(Name, EGuidFormats::Digits, Id) && Id.IsValid() &&
			Product.Asset.GetAssetName() == Name && Product.Asset.GetSubPathString().IsEmpty();
	}

	bool HasSameNativeProductIdentity(const FVoxelAssetProduct& First, const FVoxelAssetProduct& Second)
	{
		return First.Source == Second.Source && First.Kind == Second.Kind &&
			((First.Kind != TEXT("Material") && First.Kind != TEXT("Texture")) || First.SourceName == Second.SourceName);
	}
}

bool FAssetNativeBuildCommit::Execute(UObject& Source, FVoxelAssetBuild& Previous, FVoxelAssetBuild& Staged, const FString& Directory,
	TFunctionRef<bool(const FVoxelAssetBuild&, FString&)> Validate, FString& OutError, const TMap<FName, FName>& MontageSlotGroups)
{
	const FString AssetFamily = FPaths::GetCleanFilename(FPaths::GetPath(Directory));
	if (!FAssetBuildFileBackup::CheckNoPending(Staged.SourceId, AssetFamily, OutError)) return false;
	if (!Previous.IsSavedFor(Staged.SourceId))
	{
		return FAssetBuildFiles::SaveManifest(Source, Previous, Staged, OutError);
	}

	FAssetBuildProductPlan Plan;
	Plan.bNativeModel = true;
	FVoxelAssetBuild Candidate = Staged;
	FVoxelAssetBuild Destinations = Previous;
	Destinations.Products.Reset();
	Destinations.RetiredProducts.Reset();
	Destinations.SourceFiles.Reset();
	Destinations.SourceHashes.Reset();
	TSet<FSoftObjectPath> ReplacedStagingPaths;
	for (FVoxelAssetProduct& Product : Candidate.Products)
	{
		if (!IsOwnedNativeProduct(Product, Directory)) continue;
		const FVoxelAssetProduct* Match = nullptr;
		for (const FVoxelAssetProduct& Old : Previous.Products)
		{
			if (!IsOwnedNativeProduct(Old, Directory) || !HasSameNativeProductIdentity(Old, Product)) continue;
			if (Match)
			{
				OutError = TEXT("Multiple previous products share the identity of ") + Product.Asset.ToString();
				return false;
			}
			Match = &Old;
		}
		if (!Match)
		{
			// A returning product may still have a valid published package in
			// the retired set. Only reclaim a single independently verified match.
			const UObject* Generated = FAssetBuildFiles::LoadUnmodifiedAsset(Product.Asset);
			for (const FVoxelAssetProduct& Old : Previous.RetiredProducts)
			{
				if (!Generated || Old.bStagedReplacement || !IsOwnedNativeProduct(Old, Directory) ||
					!HasSameNativeProductIdentity(Old, Product) ||
					!FAssetBuildFiles::MatchesPackageHash(Old.Asset, Old.PackageHash) ||
					Previous.Products.ContainsByPredicate([&Old](const FVoxelAssetProduct& Item) { return Item.Asset == Old.Asset; }))
					continue;
				const UObject* Existing = FAssetBuildFiles::LoadUnmodifiedAsset(Old.Asset);
				if (!Existing || Existing->GetClass() != Generated->GetClass()) continue;
				if (Match)
				{
					OutError = TEXT("Multiple retired products match the returning build identity of ") + Product.Asset.ToString();
					return false;
				}
				Match = &Old;
			}
		}
		if (!Match || Match->Asset == Product.Asset)
		{
			if (!Match)
			{
				Plan.NewProducts.Add(Product);
				UE_LOG(LogTemp, Display, TEXT("New build package %s: no reusable product for %s / %s."),
					*Product.Asset.ToString(), *Product.Kind.ToString(), *Product.SourceName.ToString());
			}
			continue;
		}
		if (!FAssetBuildFiles::MatchesPackageHash(Match->Asset, Match->PackageHash))
		{
			OutError = TEXT("The previous build product changed on disk: ") + Match->Asset.ToString();
			return false;
		}
		UObject* Existing = FAssetBuildFiles::LoadUnmodifiedAsset(Match->Asset);
		UObject* Generated = FAssetBuildFiles::LoadUnmodifiedAsset(Product.Asset);
		if (!Existing || !Generated)
		{
			OutError = TEXT("The previous or staged build product is unavailable: ") + Product.Asset.ToString();
			return false;
		}
		if (Existing->GetClass() != Generated->GetClass())
		{
			Plan.NewProducts.Add(Product);
			UE_LOG(LogTemp, Display, TEXT("New build package %s: %s cannot replace %s at %s."),
				*Product.Asset.ToString(), *Generated->GetClass()->GetName(), *Existing->GetClass()->GetName(), *Match->Asset.ToString());
			continue;
		}
		FAssetBuildProductReplacement& Replacement = Plan.Replacements.AddDefaulted_GetRef();
		Replacement.Source = Product.Source;
		Replacement.Kind = Product.Kind;
		Replacement.Existing = Match->Asset;
		Replacement.Staged = Product.Asset;
		Destinations.Products.Add(*Match);
		ReplacedStagingPaths.Add(Product.Asset);
		FVoxelAssetProduct& ReplacedStage = Candidate.RetiredProducts.Add_GetRef(Product);
		ReplacedStage.bStagedReplacement = true;
		Product.Asset = Match->Asset;
	}
	if (Plan.Replacements.IsEmpty()) return FAssetBuildFiles::SaveManifest(Source, Previous, Staged, OutError);

	Candidate.RetiredProducts.RemoveAll([&Candidate](const FVoxelAssetProduct& Product)
	{
		return Candidate.Products.ContainsByPredicate([&Product](const FVoxelAssetProduct& Active) { return Active.Asset == Product.Asset; });
	});
	FVoxelAssetBuild BackupStaging = Staged;
	BackupStaging.RetiredProducts.Reset();
	FAssetBuildProductBatch Batch;
	FAssetBuildFileBackup Backup;
	if (!Batch.Capture(Plan, OutError) || !Backup.Capture(Source, Directory, Staged.SourceId, AssetFamily, Destinations, BackupStaging, OutError))
	{
		return false;
	}
	const FVoxelAssetBuild Original = Previous;
	const bool bSourceWasDirty = Source.GetOutermost()->IsDirty();
	TSet<FString> TouchedFiles;
	TSet<FString> UpdatedAssetFiles;
	TSet<FName> UpdatedPackages;
	for (const FVoxelAssetProduct& Product : Destinations.Products) UpdatedPackages.Add(Product.Asset.GetLongPackageFName());
	for (const FVoxelAssetProduct& Product : Plan.NewProducts) UpdatedPackages.Add(Product.Asset.GetLongPackageFName());
	auto SavePackage = [&Backup, &TouchedFiles, &UpdatedAssetFiles, &UpdatedPackages](UObject& Object, FString& Error)
	{
		const FString PackageName = Object.GetOutermost()->GetName();
		FString AssetFile;
		if (!FPackageName::TryConvertLongPackageNameToFilename(PackageName, AssetFile, FPackageName::GetAssetPackageExtension()) ||
			!FAssetBuildFileBackup::AddPackageFiles(PackageName, TouchedFiles))
		{
			Error = TEXT("Could not resolve the build product package: ") + PackageName;
			return false;
		}
		UpdatedAssetFiles.Add(MoveTemp(AssetFile));
		UpdatedPackages.Add(Object.GetOutermost()->GetFName());
		return Backup.Checkpoint(TouchedFiles, Error) && FAssetBuildFiles::Save(&Object, Error) && Backup.Checkpoint(TouchedFiles, Error);
	};
	auto Rollback = [&]()
	{
		Previous = Original;
		FString MemoryError;
		FString BackupError;
		const bool bMemoryRestored = Batch.Restore(MemoryError);
		TMap<FString, FString> Current;
		bool bFilesRestored = Backup.SnapshotCurrent(Current, BackupError);
		if (bFilesRestored)
		{
			for (auto It = Current.CreateIterator(); It; ++It)
			{
				if (!TouchedFiles.Contains(It.Key())) It.RemoveCurrent();
			}
			bFilesRestored = Backup.Restore(Current, BackupError);
		}
		if (bMemoryRestored && bFilesRestored)
		{
			for (FName Name : UpdatedPackages)
			{
				if (UPackage* Package = FindPackage(nullptr, *Name.ToString())) Package->SetDirtyFlag(false);
			}
			Source.GetOutermost()->SetDirtyFlag(bSourceWasDirty);
			if (!UpdatedAssetFiles.IsEmpty()) FAssetRegistryModule::GetRegistry().ScanModifiedAssetFiles(UpdatedAssetFiles.Array());
			if (Backup.MarkRolledBack(BackupError)) return;
		}
		OutError += TEXT(" Rollback could not be completed: ") + MemoryError + TEXT(" ") + BackupError;
	};
	if (!Batch.Apply([] { return false; }, OutError, MontageSlotGroups))
	{
		Rollback();
		return false;
	}
	if (!Batch.Save(SavePackage, [] { return false; }, OutError))
	{
		Rollback();
		return false;
	}
	for (FVoxelAssetProduct& Product : Candidate.Products)
	{
		if (IsOwnedNativeProduct(Product, Directory))
		{
			Product.PackageHash = FAssetBuildFiles::PackageHash(Product.Asset.GetLongPackageName());
			if (Product.PackageHash.IsEmpty())
			{
				OutError = TEXT("Could not hash the committed product: ") + Product.Asset.ToString();
				Rollback();
				return false;
			}
		}
	}
	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	Registry.ScanModifiedAssetFiles(UpdatedAssetFiles.Array());
	for (const FSoftObjectPath& Path : ReplacedStagingPaths)
	{
		TArray<FName> Referencers;
		Registry.GetReferencers(FName(*Path.GetLongPackageName()), Referencers);
		if (Candidate.Products.ContainsByPredicate([&Referencers](const FVoxelAssetProduct& Product)
		{
			return Referencers.Contains(FName(*Product.Asset.GetLongPackageName()));
		}))
		{
			OutError = TEXT("A committed product still references a staged product: ") + Path.ToString();
			Rollback();
			return false;
		}
	}
	if (!Validate(Candidate, OutError))
	{
		Rollback();
		return false;
	}
	Previous = MoveTemp(Candidate);
	if (!SavePackage(Source, OutError) || !Backup.MarkCommitted(OutError))
	{
		Rollback();
		return false;
	}
	Backup.DiscardFinalized();
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNativeBuildReuseTest, "WHFramework.Asset.NativeBuild.ReusesRetiredTexture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNativeBuildReuseTest::RunTest(const FString& Parameters)
{
	const FGuid Id = FGuid::NewGuid();
	const FString Name = TEXT("OA_Reuse_") + Id.ToString(EGuidFormats::Digits);
	const FString SourcePath = TEXT("/Game/Developers/Temp/DW034") / Name;
	UPackage* SourcePackage = CreatePackage(*SourcePath);
	UObjectAsset* Source = NewObject<UObjectAsset>(SourcePackage, *Name, RF_Public | RF_Standalone);
	Source->Id = Id;
	const FString Directory = Source->GetManagedDirectory();
	TArray<FSoftObjectPath> FixtureProducts;
	FString Error;
	ON_SCOPE_EXIT
	{
		FAssetRegistryModule::AssetCreated(Source);
		TArray<UObject*> Objects{Source};
		for (const auto& Path : FixtureProducts)
			if (Path.ResolveObject() && FPackageName::DoesPackageExist(Path.GetLongPackageName()))
				Objects.Add(Path.ResolveObject());
		FAssetBuildCleanup::DeleteProducts(Objects);
		for (const auto& Path : FixtureProducts)
			TestFalse(TEXT("Only the fixture product is removed"), FPackageName::DoesPackageExist(Path.GetLongPackageName()));
		TestFalse(TEXT("The fixture source is removed"), FPackageName::DoesPackageExist(SourcePath));
		const FString DirectoryName = FPaths::GetPath(FPackageName::LongPackageNameToFilename(Directory / TEXT("Placeholder"), TEXT(".uasset")));
		IFileManager::Get().DeleteDirectory(*DirectoryName, false, false);
	};
	const auto Build = [&Id](const FString& Hash)
	{
		FVoxelAssetBuild Result;
		Result.Id = FGuid::NewGuid();
		Result.SourceId = Id;
		Result.SourceHash = Hash;
		Result.bSaved = true;
		return Result;
	};
	const auto Texture = [&](FName Kind, FName Role, uint8 Value, FVoxelAssetProduct& Out)
	{
		const FString TextureName = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*(Directory / TextureName));
		UTexture2D* Object = NewObject<UTexture2D>(Package, *TextureName, RF_Public | RF_Standalone);
		const uint8 Pixel[] = {Value, Value, Value, 255};
		Object->Source.Init(1, 1, 1, 1, TSF_BGRA8, Pixel);
		Out.Source = Id;
		Out.Kind = Kind;
		Out.SourceName = Role;
		Out.Asset = FSoftObjectPath(Object);
		FixtureProducts.Add(Out.Asset);
		FAssetRegistryModule::AssetCreated(Object);
		if (!FAssetBuildFiles::Save(Object, Error)) return false;
		Out.PackageHash = FAssetBuildFiles::PackageHash(Package->GetName());
		return !Out.PackageHash.IsEmpty();
	};
	FVoxelAssetProduct OldSurface, Icon;
	if (!Texture(TEXT("Texture"), TEXT("Roughness"), 8, OldSurface) || !Texture(TEXT("Icon"), NAME_None, 24, Icon))
	{
		AddError(Error);
		return false;
	}
	Source->LastBuild = Build(TEXT("previous"));
	Source->LastBuild.Products.Add(Icon);
	Source->LastBuild.RetiredProducts.Add(OldSurface);
	if (!FAssetBuildFiles::Save(Source, Error)) { AddError(Error); return false; }
	for (uint8 Value : {64, 96})
	{
		FVoxelAssetProduct Surface;
		{
			const FScopedGeneratedAssetTransaction Generated;
			FVoxelAssetBuild Staged = Build(FString::FromInt(Value));
			Staged.Products.Add(Icon);
			if (!Texture(TEXT("Texture"), TEXT("Roughness"), Value, Surface)) { AddError(Error); return false; }
			Staged.Products.Add(Surface);
			if (!FAssetNativeBuildCommit::Execute(*Source, Source->LastBuild, Staged, Directory,
				[](const FVoxelAssetBuild&, FString&) { return true; }, Error))
			{
				AddError(Error);
				return false;
			}
		}
		const FVoxelAssetProduct* Current = Source->LastBuild.FindProduct(Id, TEXT("Texture"));
		if (!TestNotNull(TEXT("The material map returned to the build"), Current)) return false;
		TestEqual(TEXT("Keep the same published texture path on each build"), Current->Asset, OldSurface.Asset);
		TestTrue(TEXT("The update changed the saved texture content"), Current->PackageHash != OldSurface.PackageHash);
		if (!FAssetBuildCleanup::Cleanup(*Source, Source->LastBuild, Directory, Id, {}, Error))
		{
			AddError(Error);
			return false;
		}
		TestFalse(TEXT("The staging file does not survive cleanup"), FPackageName::DoesPackageExist(Surface.Asset.GetLongPackageName()));
		TestTrue(TEXT("The stable published package still exists"), FPackageName::DoesPackageExist(OldSurface.Asset.GetLongPackageName()));
	}
	FVoxelAssetProduct Unknown;
	if (!Texture(TEXT("Texture"), TEXT("Untracked"), 42, Unknown)) { AddError(Error); return false; }
	TestFalse(TEXT("Cleanup reports untracked packages"), FAssetBuildCleanup::Cleanup(*Source, Source->LastBuild, Directory, Id, {}, Error));
	TestTrue(TEXT("Unknown ownership is explained"), Error.Contains(TEXT("no current or retired build ownership record")));
	TestTrue(TEXT("Untracked package is preserved"), FPackageName::DoesPackageExist(Unknown.Asset.GetLongPackageName()));
	return !HasAnyErrors();
}
#endif
