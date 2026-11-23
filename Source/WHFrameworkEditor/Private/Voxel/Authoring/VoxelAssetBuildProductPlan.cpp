#include "VoxelAssetBuildProductPlan.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"

namespace
{
const FVoxelAssetProduct* FindGeneratedProduct(const FVoxelAssetBuild& Build, const FGuid& Source, FName Kind)
{
	const FVoxelAssetProduct* Active = Build.FindProduct(Source, Kind);
	if (Active && !Active->PackageHash.IsEmpty()) return Active;
	return Build.RetiredProducts.FindByPredicate([&](const FVoxelAssetProduct& Product)
	{
		return Product.Source == Source && Product.Kind == Kind;
	});
}
}

bool FVoxelAssetBuildProductPlan::Create(const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FVoxelAssetBuildProductPlan& OutPlan, FString& OutError)
{
	OutPlan = FVoxelAssetBuildProductPlan();
	OutError.Reset();
	if (!Staged.SourceId.IsValid() || !Staged.RetiredProducts.IsEmpty() || (!Previous.SourceId.IsValid() && (!Previous.Products.IsEmpty() || !Previous.RetiredProducts.IsEmpty())) ||
		(Previous.SourceId.IsValid() && Previous.SourceId != Staged.SourceId))
	{
		OutError = TEXT("Build manifests do not belong to the same voxel source.");
		return false;
	}
	auto Check = [&OutError](const FVoxelAssetBuild& Build)
	{
		TMap<FGuid, TSet<FName>> Seen;
		TSet<FSoftObjectPath> GeneratedPaths;
		for (const FVoxelAssetProduct& Product : Build.Products)
		{
			TSet<FName>& Kinds = Seen.FindOrAdd(Product.Source);
			if (!Product.Source.IsValid() || Product.Kind.IsNone() || Product.Asset.IsNull() || Kinds.Contains(Product.Kind) ||
				(!Product.PackageHash.IsEmpty() && GeneratedPaths.Contains(Product.Asset)))
			{
				OutError = TEXT("A build manifest has an invalid or ambiguous product identity.");
				return false;
			}
			Kinds.Add(Product.Kind);
			if (!Product.PackageHash.IsEmpty()) GeneratedPaths.Add(Product.Asset);
		}
		return true;
	};
	if (!Check(Previous) || !Check(Staged)) return false;
	TSet<FSoftObjectPath> PreviousGeneratedPaths;
	for (const FVoxelAssetProduct& Product : Previous.Products)
	{
		if (!Product.PackageHash.IsEmpty()) PreviousGeneratedPaths.Add(Product.Asset);
	}
	TMap<FGuid, TSet<FName>> RetiredIdentities;
	for (const FVoxelAssetProduct& Product : Previous.RetiredProducts)
	{
		TSet<FName>& Kinds = RetiredIdentities.FindOrAdd(Product.Source);
		const FVoxelAssetProduct* Active = Previous.FindProduct(Product.Source, Product.Kind);
		if (!Product.Source.IsValid() || Product.Kind.IsNone() || Product.Asset.IsNull() || Product.PackageHash.IsEmpty() ||
			Kinds.Contains(Product.Kind) || PreviousGeneratedPaths.Contains(Product.Asset) || (Active && !Active->PackageHash.IsEmpty()))
		{
			OutError = TEXT("A retired build product has an invalid or ambiguous identity.");
			return false;
		}
		Kinds.Add(Product.Kind);
		PreviousGeneratedPaths.Add(Product.Asset);
	}
	FVoxelAssetBuildProductPlan Plan;
	for (const FVoxelAssetProduct& Product : Staged.Products)
	{
		if (!Product.PackageHash.IsEmpty() && PreviousGeneratedPaths.Contains(Product.Asset))
		{
			OutError = TEXT("A staged product must not overwrite the previous build before commit.");
			return false;
		}
		const FVoxelAssetProduct* Old = FindGeneratedProduct(Previous, Product.Source, Product.Kind);
		if (Old && !Old->PackageHash.IsEmpty() && !Product.PackageHash.IsEmpty())
		{
			FVoxelAssetProductReplacement& Replacement = Plan.Replacements.AddDefaulted_GetRef();
			Replacement.Source = Product.Source;
			Replacement.Kind = Product.Kind;
			Replacement.Staged = Product.Asset;
			Replacement.Existing = Old->Asset;
		}
		else
		{
			Plan.NewProducts.Add(Product);
		}
	}
	for (const FVoxelAssetProduct& Product : Previous.Products)
	{
		const FVoxelAssetProduct* Replacement = Staged.FindProduct(Product.Source, Product.Kind);
		if (!Product.PackageHash.IsEmpty() && (!Replacement || Replacement->PackageHash.IsEmpty()))
		{
			Plan.RemovedProducts.Add(Product);
		}
	}
	OutPlan = MoveTemp(Plan);
	return true;
}

bool FVoxelAssetBuildProductPlan::ResolveReferences(TMap<UObject*, UObject*>& OutReferences, TArray<TStrongObjectPtr<UObject>>& OutKeepAlive, FString& OutError) const
{
	OutReferences.Reset();
	OutKeepAlive.Reset();
	OutError.Reset();
	if (!IsInGameThread())
	{
		OutError = TEXT("Build products must be resolved on the editor game thread.");
		return false;
	}
	TMap<UObject*, UObject*> References;
	TSet<UObject*> Destinations;
	TArray<TStrongObjectPtr<UObject>> KeepAlive;
	for (const FVoxelAssetProductReplacement& Replacement : Replacements)
	{
		UObject* Staged = Replacement.Staged.TryLoad();
		UObject* Existing = Replacement.Existing.TryLoad();
		if (!Staged || !Existing || Staged == Existing || Staged->GetClass() != Existing->GetClass() ||
			Staged->GetOutermost()->IsDirty() || Existing->GetOutermost()->IsDirty() || References.Contains(Staged) ||
			Destinations.Contains(Existing) || Destinations.Contains(Staged) || References.Contains(Existing))
		{
			OutError = TEXT("A staged or existing build product is missing, dirty, ambiguous or has a different class: ") + Replacement.Staged.ToString();
			return false;
		}
		References.Add(Staged, Existing);
		Destinations.Add(Existing);
		KeepAlive.Emplace(Staged);
		KeepAlive.Emplace(Existing);
	}
	OutReferences = MoveTemp(References);
	OutKeepAlive = MoveTemp(KeepAlive);
	return true;
}

bool FVoxelAssetBuildProductPlan::BuildCommittedManifest(const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, const UVoxelAsset& Owner, FVoxelAssetBuild& OutBuild, FString& OutError) const
{
	OutBuild = FVoxelAssetBuild();
	OutError.Reset();
	if (!IsInGameThread() || !Staged.bSaved || Staged.SourceId != Owner.Data.Id || Staged.SourceHash != FVoxelAssetBaker::SourceFingerprint(Owner) ||
		(Previous.SourceId.IsValid() && Previous.SourceId != Staged.SourceId))
	{
		OutError = TEXT("A committed manifest requires a completed build belonging to this source.");
		return false;
	}
	FVoxelAssetBuildProductPlan Canonical;
	if (!Create(Previous, Staged, Canonical, OutError)) return false;
	if (Canonical.Replacements.Num() != Replacements.Num())
	{
		OutError = TEXT("The replacement plan is incomplete or changed.");
		return false;
	}
	for (const FVoxelAssetProductReplacement& Expected : Canonical.Replacements)
	{
		if (!Replacements.ContainsByPredicate([&Expected](const FVoxelAssetProductReplacement& Actual)
			{ return Actual.Source == Expected.Source && Actual.Kind == Expected.Kind && Actual.Staged == Expected.Staged && Actual.Existing == Expected.Existing; }))
		{
			OutError = TEXT("The replacement plan no longer matches the completed build.");
			return false;
		}
	}
	FVoxelAssetBuild Candidate = Staged;
	bool bReplacedIcon = false;
	for (const FVoxelAssetProductReplacement& Replacement : Replacements)
	{
		FVoxelAssetProduct* Product = Candidate.FindProduct(Replacement.Source, Replacement.Kind);
		const FVoxelAssetProduct* Old = FindGeneratedProduct(Previous, Replacement.Source, Replacement.Kind);
		if (!Product || !Old || Product->Asset != Replacement.Staged || Old->Asset != Replacement.Existing ||
			Product->PackageHash.IsEmpty() || Old->PackageHash.IsEmpty())
		{
			OutError = TEXT("The product replacement plan no longer matches the build manifests.");
			return false;
		}
		Product->Asset = Replacement.Existing;
		bReplacedIcon |= Replacement.Kind == TEXT("Icon");
	}
	Candidate.RetiredProducts = Previous.RetiredProducts;
	for (const FVoxelAssetProductReplacement& Replacement : Replacements)
	{
		Candidate.RetiredProducts.RemoveAll([&Replacement](const FVoxelAssetProduct& Product)
		{
			return Product.Source == Replacement.Source && Product.Kind == Replacement.Kind;
		});
	}
	Candidate.RetiredProducts.Append(RemovedProducts);
	if (bReplacedIcon)
	{
		if (Previous.SourceFiles.Num() != 1 || Staged.SourceFiles.Num() != 1)
		{
			OutError = TEXT("The generated icon must have exactly one previous and one staged source file.");
			return false;
		}
		const FString& PreviousFile = Previous.SourceFiles[0];
		const FString* StagedHash = Staged.SourceHashes.Find(Staged.SourceFiles[0]);
		FString PreviousFilename;
		if (!StagedHash || StagedHash->IsEmpty() || !PreviousFile.StartsWith(TEXT("/")) ||
			!FPackageName::TryConvertLongPackageNameToFilename(FPaths::ChangeExtension(PreviousFile, TEXT("")), PreviousFilename, TEXT(".png")) ||
			FVoxelAssetBaker::FileHash(PreviousFilename) != *StagedHash)
		{
			OutError = TEXT("The existing icon source file has not been updated to the staged image.");
			return false;
		}
		Candidate.SourceFiles = {PreviousFile};
		Candidate.SourceHashes.Reset();
		Candidate.SourceHashes.Add(PreviousFile, *StagedHash);
	}
	for (FVoxelAssetProduct& Product : Candidate.Products)
	{
		if (Product.PackageHash.IsEmpty()) continue;
		Product.PackageHash = FVoxelAssetBaker::PackageHash(Product.Asset.GetLongPackageName());
		if (Product.PackageHash.IsEmpty())
		{
			OutError = TEXT("An updated product package could not be hashed: ") + Product.Asset.ToString();
			return false;
		}
	}
	if (!FVoxelAssetBaker::ValidateProducts(Candidate, OutError, &Owner)) return false;
	OutBuild = MoveTemp(Candidate);
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Engine/Texture2D.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetBuildProductPlanTest, "WHFramework.VoxelAsset.Build.ProductPlan", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetBuildProductPlanTest::RunTest(const FString& Parameters)
{
	FVoxelAssetBuild Previous;
	Previous.SourceId = FGuid::NewGuid();
	FVoxelAssetBuild Staged;
	Staged.SourceId = Previous.SourceId;
	const FGuid Part = FGuid::NewGuid();
	const FGuid Removed = FGuid::NewGuid();
	const FGuid Added = FGuid::NewGuid();
	auto Add = [](FVoxelAssetBuild& Build, const FGuid& Id, FName Kind, const TCHAR* Path, bool bGenerated)
	{
		FVoxelAssetProduct& Product = Build.Products.AddDefaulted_GetRef();
		Product.Source = Id;
		Product.Kind = Kind;
		Product.Asset = FSoftObjectPath(Path);
		Product.PackageHash = bGenerated ? TEXT("generated") : FString();
	};
	Add(Previous, Part, TEXT("PartMesh"), TEXT("/Game/Old.Old"), true);
	Add(Previous, Removed, TEXT("Animation"), TEXT("/Game/Removed.Removed"), true);
	Add(Staged, Part, TEXT("PartMesh"), TEXT("/Game/Staged.Staged"), true);
	Add(Staged, Added, TEXT("Animation"), TEXT("/Game/Added.Added"), true);
	FVoxelAssetBuildProductPlan Plan;
	FString Error;
	if (!TestTrue(TEXT("A valid pair of manifests can be planned"), FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, Error))) return false;
	TestEqual(TEXT("One product retains its identity"), Plan.Replacements.Num(), 1);
	TestEqual(TEXT("One product is new"), Plan.NewProducts.Num(), 1);
	TestEqual(TEXT("One product was removed"), Plan.RemovedProducts.Num(), 1);
	if (Plan.Replacements.Num() == 1)
	{
		TestTrue(TEXT("The existing object is the replacement destination"), Plan.Replacements[0].Existing == Previous.Products[0].Asset);
		TestTrue(TEXT("The temporary object is the replacement source"), Plan.Replacements[0].Staged == Staged.Products[0].Asset);
	}
	Previous.RetiredProducts.Add(Previous.Products[1]);
	Previous.Products.RemoveAt(1);
	Add(Staged, Removed, TEXT("Animation"), TEXT("/Game/Restored.Restored"), true);
	if (!TestTrue(TEXT("A retired identity can be reused"), FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, Error))) return false;
	TestTrue(TEXT("The restored product targets its original asset"), Plan.Replacements.ContainsByPredicate([&Previous, Removed](const FVoxelAssetProductReplacement& Pair)
	{
		return Pair.Source == Removed && Pair.Existing == Previous.RetiredProducts[0].Asset;
	}));
	Staged.Products.Pop();
	Previous.Products.Add(Previous.RetiredProducts[0]);
	Previous.RetiredProducts.Reset();
	const FVoxelAssetProduct Duplicate = Staged.Products[0];
	Staged.Products.Add(Duplicate);
	TestFalse(TEXT("Duplicate source and kind cannot be mapped ambiguously"), FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, Error));
	Staged.Products.Pop();
	Staged.Products[0].Asset = Previous.Products[0].Asset;
	TestFalse(TEXT("Staging cannot overwrite a previous product"), FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, Error));
	Staged.Products[0].Asset = FSoftObjectPath(TEXT("/Game/Staged.Staged"));
	const FGuid Shared = FGuid::NewGuid();
	Add(Previous, Shared, TEXT("Material"), TEXT("/Game/Shared.Shared"), false);
	Add(Staged, Shared, TEXT("Material"), TEXT("/Game/Generated.Generated"), true);
	if (!TestTrue(TEXT("An external material can be replaced by a generated material"), FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, Error))) return false;
	TestEqual(TEXT("External assets are not included in generated removals"), Plan.RemovedProducts.Num(), 1);
	Previous.Products.Last().PackageHash = TEXT("generated");
	Staged.Products.Last().PackageHash.Reset();
	if (!TestTrue(TEXT("A generated material can be replaced by an external material"), FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, Error))) return false;
	TestEqual(TEXT("The retired generated material is included in removals"), Plan.RemovedProducts.Num(), 2);
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* OldPackage = CreatePackage(*(TEXT("/Game/VoxelAssetPlan/Old_") + Suffix));
	UPackage* NewPackage = CreatePackage(*(TEXT("/Game/VoxelAssetPlan/New_") + Suffix));
	TStrongObjectPtr<UTexture2D> OldObject(NewObject<UTexture2D>(OldPackage, TEXT("Asset"), RF_Public | RF_Standalone));
	TStrongObjectPtr<UTexture2D> NewObjectValue(NewObject<UTexture2D>(NewPackage, TEXT("Asset"), RF_Public | RF_Standalone));
	OldPackage->SetDirtyFlag(false);
	NewPackage->SetDirtyFlag(false);
	FVoxelAssetBuildProductPlan LoadedPlan;
	FVoxelAssetProductReplacement& LoadedPair = LoadedPlan.Replacements.AddDefaulted_GetRef();
	LoadedPair.Staged = FSoftObjectPath(NewObjectValue.Get());
	LoadedPair.Existing = FSoftObjectPath(OldObject.Get());
	TMap<UObject*, UObject*> References;
	TArray<TStrongObjectPtr<UObject>> KeepAlive;
	TestTrue(TEXT("Loaded clean assets resolve to a reference map"), LoadedPlan.ResolveReferences(References, KeepAlive, Error));
	TestTrue(TEXT("The staged object maps to the previous object"), References.FindRef(NewObjectValue.Get()) == OldObject.Get());
	UPackage* AnotherPackage = CreatePackage(*(TEXT("/Game/VoxelAssetPlan/Other_") + Suffix));
	TStrongObjectPtr<UTexture2D> AnotherObject(NewObject<UTexture2D>(AnotherPackage, TEXT("Asset"), RF_Public | RF_Standalone));
	AnotherPackage->SetDirtyFlag(false);
	FVoxelAssetProductReplacement& DuplicateDestination = LoadedPlan.Replacements.AddDefaulted_GetRef();
	DuplicateDestination.Staged = FSoftObjectPath(AnotherObject.Get());
	DuplicateDestination.Existing = FSoftObjectPath(OldObject.Get());
	TestFalse(TEXT("Two staged assets cannot share a replacement destination"), LoadedPlan.ResolveReferences(References, KeepAlive, Error));
	TestTrue(TEXT("Ambiguous destinations do not expose a partial map"), References.IsEmpty() && KeepAlive.IsEmpty());
	DuplicateDestination.Staged = FSoftObjectPath(OldObject.Get());
	DuplicateDestination.Existing = FSoftObjectPath(AnotherObject.Get());
	TestFalse(TEXT("A destination cannot also be a staged asset"), LoadedPlan.ResolveReferences(References, KeepAlive, Error));
	LoadedPlan.Replacements.Pop();
	OldPackage->SetDirtyFlag(true);
	TestFalse(TEXT("An existing product with unsaved edits cannot be replaced"), LoadedPlan.ResolveReferences(References, KeepAlive, Error));
	TestTrue(TEXT("Failed resolution does not expose a partial map"), References.IsEmpty() && KeepAlive.IsEmpty());
	OldPackage->SetDirtyFlag(false);
	return true;
}
#endif
