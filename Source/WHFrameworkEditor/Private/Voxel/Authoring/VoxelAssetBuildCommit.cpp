#include "VoxelAssetBuildCommit.h"
#include "VoxelAssetIconSource.h"

#include "EditorFramework/AssetImportData.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/VoxelEditorAssetIO.h"
#include "VoxelAssetBuildFileBackup.h"
#include "VoxelAssetBuildProductBatch.h"
#include "VoxelAssetBuildProductPlan.h"

namespace
{
void AddPackageFiles(const FString& PackageName, TSet<FString>& OutFiles)
{
	FString Filename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(PackageName, Filename, FPackageName::GetAssetPackageExtension())) return;
	OutFiles.Add(FPaths::ConvertRelativePathToFull(Filename));
	for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
	{
		OutFiles.Add(FPaths::ConvertRelativePathToFull(FPaths::ChangeExtension(Filename, Extension)));
	}
}
}

bool FVoxelAssetBuildCommit::Execute(UVoxelAsset& Source, const FVoxelAssetBuild& Staged, TFunctionRef<bool()> IsCancelled, FVoxelAssetBuild& OutBuild, FString& OutError)
{
	OutBuild = FVoxelAssetBuild();
	OutError.Reset();
	if (!IsInGameThread() || Source.GetOutermost()->IsDirty() || !Staged.bSaved ||
		Staged.SourceId != Source.Data.Id || Staged.SourceHash != FVoxelAssetBaker::SourceFingerprint(Source) || IsCancelled())
	{
		OutError = TEXT("A clean saved source and completed build are required for build commit.");
		return false;
	}
	if (!FVoxelAssetBuildFileBackup::CheckNoPending(Source, OutError)) return false;
	if (!RecoverRetired(Source, OutError)) return false;
	const FVoxelAssetBuild Previous = Source.LastBuild;
	if ((!Previous.Products.IsEmpty() && (!Previous.bSaved || !FVoxelAssetBaker::ValidateProducts(Previous, OutError, &Source))) ||
		!FVoxelAssetBaker::ValidateProducts(Staged, OutError, &Source))
	{
		if (OutError.IsEmpty()) OutError = TEXT("The previous or staged build is not safely saved.");
		return false;
	}
	FVoxelAssetBuildProductPlan Plan;
	FVoxelAssetBuildProductBatch Batch;
	FVoxelAssetBuildFileBackup Backup;
	if (!FVoxelAssetBuildProductPlan::Create(Previous, Staged, Plan, OutError)) return false;
	FVoxelAssetBuild ProductsToValidate = Previous;
	for (const FVoxelAssetProductReplacement& Replacement : Plan.Replacements)
	{
		const FVoxelAssetProduct* Retired = Previous.RetiredProducts.FindByPredicate([&Replacement](const FVoxelAssetProduct& Product)
		{
			return Product.Source == Replacement.Source && Product.Kind == Replacement.Kind && Product.Asset == Replacement.Existing;
		});
		if (!Retired) continue;
		ProductsToValidate.Products.RemoveAll([Retired](const FVoxelAssetProduct& Product)
		{
			return Product.Source == Retired->Source && Product.Kind == Retired->Kind;
		});
		ProductsToValidate.Products.Add(*Retired);
	}
	if ((!Previous.Products.IsEmpty() && !FVoxelAssetBaker::ValidateProducts(ProductsToValidate, OutError, &Source)) || !Batch.Capture(Plan, OutError) ||
		!Backup.Capture(Source, Previous, Staged, OutError)) return false;
	TSet<FString> TouchedFiles;
	bool bSourceChanged = false;
	UTexture2D* ReboundIcon = nullptr;
	FAssetImportInfo PreviousIconImport;
	auto Rollback = [&]()
	{
		const FString Failure = OutError;
		FString RestoreError;
		if (bSourceChanged)
		{
			Source.LastBuild = Previous;
			Source.MarkPackageDirty();
		}
		if (ReboundIcon && ReboundIcon->AssetImportData)
		{
			ReboundIcon->AssetImportData->SourceData = PreviousIconImport;
		}
		const bool bMemoryRestored = Batch.Restore(RestoreError);
		if (!bMemoryRestored) OutError = Failure + TEXT(" In-memory rollback failed: ") + RestoreError;
		else OutError = Failure;
		TMap<FString, FString> Current;
		if (!Backup.SnapshotCurrent(Current, RestoreError))
		{
			OutError += TEXT(" Cannot inspect files for rollback: ") + RestoreError;
			return;
		}
		for (auto It = Current.CreateIterator(); It; ++It)
		{
			if (!TouchedFiles.Contains(It.Key())) It.RemoveCurrent();
		}
		const bool bFilesRestored = Backup.Restore(Current, RestoreError);
		if (!bFilesRestored) OutError += TEXT(" File rollback failed: ") + RestoreError;
		if (bMemoryRestored && bFilesRestored && !Backup.MarkRolledBack(RestoreError))
		{
			OutError += TEXT(" Cannot finalize rollback journal: ") + RestoreError;
		}
	};
	if (!Batch.Apply(IsCancelled, OutError))
	{
		Rollback();
		return false;
	}
	const bool bReplacedIcon = Plan.Replacements.ContainsByPredicate([](const FVoxelAssetProductReplacement& Item) { return Item.Kind == TEXT("Icon"); });
	if (bReplacedIcon)
	{
		FString OldFile, NewFile;
		TArray64<uint8> Bytes;
		if (Previous.SourceFiles.Num() != 1 || Staged.SourceFiles.Num() != 1 ||
			!VoxelAssetIconSource::Resolve(Previous.SourceFiles[0], OldFile) ||
			!VoxelAssetIconSource::ResolveExisting(Staged.SourceFiles[0], NewFile) ||
			!FFileHelper::LoadFileToArray(Bytes, *NewFile))
		{
			OutError = TEXT("Cannot read the staged icon source.");
			Rollback();
			return false;
		}
		const FString* PreviousHash = Previous.SourceHashes.Find(Previous.SourceFiles[0]);
		if (IFileManager::Get().FileExists(*OldFile) && (!PreviousHash || FVoxelAssetBaker::FileHash(OldFile) != *PreviousHash))
		{
			OutError = TEXT("The destination icon source already exists with different contents.");
			Rollback();
			return false;
		}
		const FVoxelAssetProductReplacement* IconReplacement = Plan.Replacements.FindByPredicate([](const FVoxelAssetProductReplacement& Item) { return Item.Kind == TEXT("Icon"); });
		ReboundIcon = IconReplacement ? Cast<UTexture2D>(IconReplacement->Existing.TryLoad()) : nullptr;
		if (!ReboundIcon || !ReboundIcon->AssetImportData)
		{
			OutError = TEXT("The existing icon has no import source metadata.");
			Rollback();
			return false;
		}
		PreviousIconImport = ReboundIcon->AssetImportData->GetSourceData();
		TouchedFiles.Add(FPaths::ConvertRelativePathToFull(OldFile));
		if (!IFileManager::Get().MakeDirectory(*FPaths::GetPath(OldFile), true) || !Backup.Checkpoint(TouchedFiles, OutError) || !FVoxelEditorAssetIO::SaveBytesAtomically(Bytes, OldFile, OutError) ||
			!Backup.Checkpoint(TouchedFiles, OutError))
		{
			Rollback();
			return false;
		}
		ReboundIcon->AssetImportData->Modify();
		ReboundIcon->AssetImportData->Update(OldFile);
	}
	if (!Batch.Save([&TouchedFiles, &Backup](UObject& Product, FString& Error)
	{
		AddPackageFiles(Product.GetOutermost()->GetName(), TouchedFiles);
		return Backup.Checkpoint(TouchedFiles, Error) && FVoxelEditorAssetIO::Save(&Product, Error) && Backup.Checkpoint(TouchedFiles, Error);
	}, IsCancelled, OutError))
	{
		Rollback();
		return false;
	}
	FVoxelAssetBuild Committed;
	if (IsCancelled() || !Plan.BuildCommittedManifest(Previous, Staged, Source, Committed, OutError))
	{
		if (OutError.IsEmpty()) OutError = TEXT("Build commit cancelled.");
		Rollback();
		return false;
	}
	Source.Modify();
	Source.LastBuild = Committed;
	Source.MarkPackageDirty();
	bSourceChanged = true;
	AddPackageFiles(Source.GetOutermost()->GetName(), TouchedFiles);
	if (!Backup.Checkpoint(TouchedFiles, OutError) || !FVoxelEditorAssetIO::Save(&Source, OutError) ||
		!Backup.Checkpoint(TouchedFiles, OutError) || !Backup.MarkCommitted(OutError))
	{
		Rollback();
		return false;
	}
	OutBuild = MoveTemp(Committed);
	FPropertyChangedEvent Event(FindFProperty<FProperty>(UVoxelAsset::StaticClass(), GET_MEMBER_NAME_CHECKED(UVoxelAsset, LastBuild)));
	Source.PostEditChangeProperty(Event);
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetBuildCommitPreflightTest, "WHFramework.VoxelAsset.Build.CommitPreflight", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetBuildCommitPreflightTest::RunTest(const FString& Parameters)
{
	const FString Name = TEXT("VoxelCommitPreflight_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/") + Name));
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, *Name, RF_Public | RF_Standalone));
	Source->Data.Id = FGuid::NewGuid();
	Source->LastBuild.Id = FGuid::NewGuid();
	const FGuid OriginalBuild = Source->LastBuild.Id;
	FVoxelAssetBuild Staged;
	Staged.SourceId = Source->Data.Id;
	Staged.Id = FGuid::NewGuid();
	FVoxelAssetBuild Output;
	FString Error;
	Package->SetDirtyFlag(true);
	TestFalse(TEXT("A dirty source is rejected"), FVoxelAssetBuildCommit::Execute(*Source, Staged, [] { return false; }, Output, Error));
	TestTrue(TEXT("The dirty state is preserved"), Package->IsDirty());
	TestEqual(TEXT("Rejection leaves the previous build unchanged"), Source->LastBuild.Id, OriginalBuild);
	Package->SetDirtyFlag(false);
	TestFalse(TEXT("An unsaved staged build is rejected"), FVoxelAssetBuildCommit::Execute(*Source, Staged, [] { return false; }, Output, Error));
	TestFalse(TEXT("Rejected validation does not dirty the source"), Package->IsDirty());
	TestEqual(TEXT("The previous build remains intact"), Source->LastBuild.Id, OriginalBuild);
	Staged.bSaved = true;
	Staged.SourceHash = TEXT("stale-fingerprint");
	TestFalse(TEXT("A build from a different source revision is rejected"), FVoxelAssetBuildCommit::Execute(*Source, Staged, [] { return false; }, Output, Error));
	TestFalse(TEXT("A stale build does not dirty the source"), Package->IsDirty());
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FVoxelAssetBuildCommitRebuildTest, "WHFramework.VoxelAsset.Build.RebuildRetainsProducts", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FVoxelAssetBuildCommitRebuildTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	FString SourcePath;
	if (FParse::Value(FCommandLine::Get(), TEXT("VoxelBuildCommitSource="), SourcePath))
	{
		OutBeautifiedNames.Add(TEXT("Source"));
		OutTestCommands.Add(SourcePath);
	}
}

bool FVoxelAssetBuildCommitRebuildTest::RunTest(const FString& Parameters)
{
	UVoxelAsset* Template = LoadObject<UVoxelAsset>(nullptr, *Parameters);
	if (!TestNotNull(TEXT("The rebuild fixture source is available"), Template)) return false;
	const FString Name = TEXT("VA_Commit_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test") / Name));
	TStrongObjectPtr<UVoxelAsset> Source(DuplicateObject<UVoxelAsset>(Template, Package, *Name));
	if (!TestTrue(TEXT("A source can be duplicated"), Source.IsValid())) return false;
	Source->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
	FAssetRegistryModule::AssetCreated(Source.Get());
	FString Error;
	if (!FVoxelEditorAssetIO::Save(Source.Get(), Error)) { AddError(TEXT("Save fixture: ") + Error); return false; }
	if (!TestNotEqual(TEXT("The fixture owns an independent GUID"), Source->Data.Id, Template->Data.Id) ||
		!TestFalse(TEXT("The fixture starts without an earlier build"), Source->LastBuild.Id.IsValid())) return false;
	FVoxelAssetBuild FirstStage;
	FVoxelAssetBuild First;
	const FString Hash = FVoxelAssetBaker::SourceFingerprint(*Source);
	if (!FVoxelAssetBaker::Build(Source->Data, Hash, FGuid::NewGuid(), [] { return false; }, FirstStage, Error, Source->GetRenderMode(), Source->ThumbnailFraming) ||
		!FVoxelAssetBuildCommit::Execute(*Source, FirstStage, [] { return false; }, First, Error))
	{
		AddError(TEXT("First build: ") + Error);
		return false;
	}
	// Edit an exposed cell in the isolated copy before rebuilding, so this
	// exercises a real geometry change as well as stable product identities.
	FVoxelAssetPart* EditedPart = Source->Data.Parts.FindByPredicate([](const FVoxelAssetPart& Part)
	{
		return Part.bVisible && Part.Cells.Num() > 1;
	});
	if (!TestNotNull(TEXT("The fixture has editable geometry"), EditedPart)) return false;
	int32 SurfaceCell = 0;
	for (int32 Index = 1; Index < EditedPart->Cells.Num(); ++Index)
	{
		if (EditedPart->Cells[Index].Position.X > EditedPart->Cells[SurfaceCell].Position.X) SurfaceCell = Index;
	}
	EditedPart->Cells.RemoveAt(SurfaceCell);
	Source->MarkPackageDirty();
	if (!FVoxelEditorAssetIO::Save(Source.Get(), Error)) { AddError(TEXT("Save edited fixture: ") + Error); return false; }
	const FString EditedHash = FVoxelAssetBaker::SourceFingerprint(*Source);
	if (!TestNotEqual(TEXT("The geometry edit changes the source fingerprint"), Hash, EditedHash)) return false;
	FVoxelAssetBuild SecondStage;
	FVoxelAssetBuild Second;
	if (!FVoxelAssetBaker::Build(Source->Data, EditedHash, FGuid::NewGuid(), [] { return false; }, SecondStage, Error, Source->GetRenderMode(), Source->ThumbnailFraming) ||
		!FVoxelAssetBuildCommit::Execute(*Source, SecondStage, [] { return false; }, Second, Error))
	{
		AddError(TEXT("Repeated build: ") + Error);
		return false;
	}
	TestNotEqual(TEXT("The rebuild has its own build identity"), First.Id, Second.Id);
	for (const FVoxelAssetProduct& Product : First.Products)
	{
		const FVoxelAssetProduct* Rebuilt = Second.FindProduct(Product.Source, Product.Kind);
		if (!TestNotNull(TEXT("The rebuilt product still exists"), Rebuilt)) continue;
		TestTrue(TEXT("The rebuilt product keeps its object path"), Product.Asset == Rebuilt->Asset);
	}
	TestTrue(TEXT("The committed products validate"), FVoxelAssetBaker::ValidateProducts(Source->LastBuild, Error, Source.Get()));
	AddInfo(TEXT("Rebuild fixture: ") + Source->GetPathName());
	return true;
}
#endif
