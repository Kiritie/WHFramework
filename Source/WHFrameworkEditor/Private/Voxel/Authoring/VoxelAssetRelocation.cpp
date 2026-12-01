#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "VoxelAssetIconSource.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "Misc/FileHelper.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace VoxelAssetRelocationPrivate
{
#if WITH_DEV_AUTOMATION_TESTS
	int32 FailAfterAssetMoves = INDEX_NONE;
#endif
	bool CheckDirtyReferencers(IAssetRegistry& Registry, FName PackageName, FString& Error)
	{
		TArray<FName> Referencers;
		if (!Registry.GetReferencers(PackageName, Referencers))
		{
			Error = TEXT("Could not enumerate referencing packages for ") + PackageName.ToString();
			return false;
		}
		for (FName Name : Referencers)
		{
			if (const UPackage* Package = FindPackage(nullptr, *Name.ToString()); Package && Package->IsDirty())
			{
				Error = TEXT("Save or close the modified referencing package before relocation: ") + Name.ToString();
				return false;
			}
		}
		return true;
	}
}

bool FVoxelAssetEditing::PlanManagedRelocation(const UVoxelAsset& InAsset, TMap<FSoftObjectPath, FString>& OutDestinations, FString& OutError)
{
	OutDestinations.Reset();
	OutError.Reset();
	if (!IsInGameThread() || !InAsset.Data.Id.IsValid())
	{
		OutError = TEXT("Relocation planning requires a valid voxel identity on the editor game thread.");
		return false;
	}
	const FVoxelAssetPaths& Paths = InAsset.Data.Paths;
	const FString OldDirectory = Paths.Meshes;
	const FString Suffix = TEXT("/__ExternalAsset__/Voxels/") + InAsset.Data.Id.ToString(EGuidFormats::Digits);
	const FString NewDirectory = InAsset.GetManagedRoot() / InAsset.Data.Id.ToString(EGuidFormats::Digits);
	const FString OldMount = OldDirectory.EndsWith(Suffix, ESearchCase::CaseSensitive) ? OldDirectory.LeftChop(Suffix.Len()) : FString();
	if (!OldDirectory.EndsWith(Suffix, ESearchCase::CaseSensitive) ||
		!OldMount.StartsWith(TEXT("/")) || OldMount.Len() < 2 || OldMount.Mid(1).Contains(TEXT("/")) ||
		!FPackageName::IsValidLongPackageName(OldDirectory) || !FPackageName::IsValidLongPackageName(NewDirectory) ||
		OldDirectory != Paths.Materials || OldDirectory != Paths.Animations || OldDirectory != Paths.Textures ||
		OldDirectory != Paths.DataAssets || OldDirectory != Paths.IconSources)
	{
		OutError = TEXT("The previous output paths do not identify one valid voxel GUID directory; no relocation was planned.");
		return false;
	}
	if (OldDirectory == NewDirectory)
	{
		OutError = TEXT("The managed directory already belongs to the current mount.");
		return false;
	}
	if (!ValidateUniqueIdentity(InAsset, OutError)) return false;
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	Registry.WaitForCompletion();
	TArray<FAssetData> Existing;
	if (!Registry.GetAssetsByPath(FName(*OldDirectory), Existing, true))
	{
		OutError = TEXT("Could not enumerate the previous voxel identity directory.");
		return false;
	}
	// Newly saved packages can be present as assets before their dependency nodes have
	// been gathered. Refresh the source and products before querying referencers.
	TArray<FString> SavedPackages;
	SavedPackages.Add(FPackageName::LongPackageNameToFilename(InAsset.GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension()));
	for (const FAssetData& Entry : Existing)
	{
		SavedPackages.Add(FPackageName::LongPackageNameToFilename(Entry.PackageName.ToString(), FPackageName::GetAssetPackageExtension()));
	}
	Registry.ScanFilesSynchronous(SavedPackages, true);
	for (const FAssetData& Entry : Existing)
	{
		if (!VoxelAssetRelocationPrivate::CheckDirtyReferencers(Registry, Entry.PackageName, OutError))
		{
			OutDestinations.Reset();
			return false;
		}
		const FString PackageName = Entry.PackageName.ToString();
		FGuid ProductId;
		if (FPaths::GetPath(PackageName) != OldDirectory || Entry.IsRedirector() ||
			!FGuid::ParseExact(Entry.AssetName.ToString(), EGuidFormats::Digits, ProductId) || !ProductId.IsValid() ||
			FPackageName::GetLongPackageAssetName(PackageName) != Entry.AssetName.ToString())
		{
			OutDestinations.Reset();
			OutError = TEXT("The old identity directory contains an unexpected asset or subdirectory: ") + Entry.GetObjectPathString();
			return false;
		}
		const FString Destination = NewDirectory / Entry.AssetName.ToString();
		if (FPackageName::DoesPackageExist(Destination) || FindPackage(nullptr, *Destination))
		{
			OutDestinations.Reset();
			OutError = TEXT("The destination package already exists: ") + Destination;
			return false;
		}
		if (Entry.IsAssetLoaded())
		{
			const UObject* Loaded = Entry.GetAsset();
			if (!Loaded || Loaded->GetOutermost()->IsDirty())
			{
				OutDestinations.Reset();
				OutError = TEXT("A source product is dirty or cannot be loaded: ") + Entry.GetObjectPathString();
				return false;
			}
		}
		OutDestinations.Add(Entry.GetSoftObjectPath(), Destination);
	}
	TArray<FVoxelAssetProduct> RecordedProducts = InAsset.LastBuild.Products;
	RecordedProducts.Append(InAsset.LastBuild.RetiredProducts);
	for (const FVoxelAssetProduct& Product : RecordedProducts)
	{
		if (Product.PackageHash.IsEmpty()) continue;
		if (!OutDestinations.Contains(Product.Asset) || FVoxelAssetBaker::PackageHash(Product.Asset.GetLongPackageName()) != Product.PackageHash)
		{
			OutDestinations.Reset();
			OutError = TEXT("A recorded generated product is missing or changed; rebuild or repair the source before relocation: ") + Product.Asset.ToString();
			return false;
		}
	}
	return true;
}

bool FVoxelAssetEditing::ExecuteManagedRelocation(UVoxelAsset& InAsset, FString& OutReport)
{
	OutReport.Reset();
	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor || !InAsset.Data.Id.IsValid())
	{
		OutReport = TEXT("Relocation requires the editor game thread with PIE stopped and a valid source GUID.");
		return false;
	}
	if (InAsset.GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(InAsset.GetOutermost()->GetName()))
	{
		OutReport = TEXT("Save the voxel source before starting or resuming relocation.");
		return false;
	}
	const FString JournalFile = FPaths::ProjectSavedDir() / TEXT("Voxels") / InAsset.Data.Id.ToString(EGuidFormats::Digits) / TEXT("Relocation.json");
	TSharedPtr<FJsonObject> Journal;
	if (IFileManager::Get().FileExists(*JournalFile))
	{
		FString Json;
		if (!FFileHelper::LoadFileToString(Json, *JournalFile) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid())
		{
			OutReport = TEXT("Cannot read the relocation journal; no assets were moved: ") + JournalFile;
			return false;
		}
		FString PreviousId, PreviousSource, PreviousDestination;
		bool bPreviousComplete = false;
		if (Journal->TryGetBoolField(TEXT("Complete"), bPreviousComplete) && bPreviousComplete &&
			Journal->TryGetStringField(TEXT("SourceId"), PreviousId) && PreviousId == InAsset.Data.Id.ToString(EGuidFormats::Digits) &&
			Journal->TryGetStringField(TEXT("SourceObject"), PreviousSource) && Journal->TryGetStringField(TEXT("NewDirectory"), PreviousDestination) &&
			(PreviousSource != InAsset.GetPathName() || PreviousDestination != InAsset.GetManagedRoot() / PreviousId))
		{
			const FString ArchivedJournal = FPaths::GetPath(JournalFile) / (TEXT("Relocation_") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".json"));
			if (!IFileManager::Get().Move(*ArchivedJournal, *JournalFile, false))
			{
				OutReport = TEXT("Cannot archive the previous completed relocation journal: ") + JournalFile;
				return false;
			}
			return ExecuteManagedRelocation(InAsset, OutReport);
		}
	}
	else
	{
		TMap<FSoftObjectPath, FString> Plan;
		if (!PlanManagedRelocation(InAsset, Plan, OutReport)) return false;
		Journal = MakeShared<FJsonObject>();
		Journal->SetStringField(TEXT("SourceId"), InAsset.Data.Id.ToString(EGuidFormats::Digits));
		Journal->SetStringField(TEXT("SourceObject"), InAsset.GetPathName());
		Journal->SetStringField(TEXT("OldDirectory"), InAsset.Data.Paths.Meshes);
		Journal->SetStringField(TEXT("NewDirectory"), InAsset.GetManagedRoot() / InAsset.Data.Id.ToString(EGuidFormats::Digits));
		TArray<TSharedPtr<FJsonValue>> Entries;
		for (const TPair<FSoftObjectPath, FString>& Entry : Plan)
		{
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("Old"), Entry.Key.ToString());
			Item->SetStringField(TEXT("NewPackage"), Entry.Value);
			Item->SetBoolField(TEXT("Moved"), false);
			Entries.Add(MakeShared<FJsonValueObject>(Item));
		}
		Journal->SetArrayField(TEXT("Assets"), Entries);
		TArray<FString> Filenames;
		IFileManager::Get().FindFiles(Filenames, *(FPackageName::LongPackageNameToFilename(InAsset.Data.Paths.Meshes) / TEXT("*.png")), true, false);
		FString ManagedIconPlaceholder;
		const FString Placeholder = InAsset.Data.Paths.Meshes / (InAsset.Data.Id.ToString(EGuidFormats::Digits) + TEXT(".png"));
		if (!VoxelAssetIconSource::Resolve(Placeholder, ManagedIconPlaceholder))
		{
			OutReport = TEXT("Cannot resolve the managed icon source directory.");
			return false;
		}
		TArray<FString> ExternalFilenames;
		IFileManager::Get().FindFiles(ExternalFilenames, *(FPaths::GetPath(ManagedIconPlaceholder) / TEXT("*.png")), true, false);
		for (const FString& Filename : ExternalFilenames)
		{
			if (Filenames.Contains(Filename))
			{
				OutReport = TEXT("An icon source exists in both Content and Assets: ") + Filename;
				return false;
			}
			Filenames.Add(Filename);
		}
		TArray<TSharedPtr<FJsonValue>> Files;
		for (const FString& Filename : Filenames)
		{
			FGuid FileId;
			if (!FGuid::ParseExact(FPaths::GetBaseFilename(Filename), EGuidFormats::Digits, FileId) || !FileId.IsValid())
			{
				OutReport = TEXT("The old identity directory contains a PNG without a GUID name: ") + Filename;
				return false;
			}
			const FString Old = InAsset.Data.Paths.Meshes / Filename;
			const FString New = (InAsset.GetManagedRoot() / InAsset.Data.Id.ToString(EGuidFormats::Digits)) / Filename;
			FString OldFile;
			FString NewFile;
			if (!VoxelAssetIconSource::ResolveExisting(Old, OldFile) || !VoxelAssetIconSource::Resolve(New, NewFile))
			{
				OutReport = TEXT("An icon source path cannot be resolved: ") + Filename;
				return false;
			}
			const FString Hash = FVoxelAssetBaker::FileHash(OldFile);
			if (Hash.IsEmpty() || IFileManager::Get().FileExists(*NewFile))
			{
				OutReport = TEXT("An icon source is unreadable or its destination exists: ") + Filename;
				return false;
			}
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("Old"), Old);
			Item->SetStringField(TEXT("New"), New);
			Item->SetStringField(TEXT("Hash"), Hash);
			Item->SetBoolField(TEXT("Moved"), false);
			Files.Add(MakeShared<FJsonValueObject>(Item));
		}
		Journal->SetArrayField(TEXT("Files"), Files);
		for (const FString& SourceFile : InAsset.LastBuild.SourceFiles)
		{
			const FString* ExpectedHash = InAsset.LastBuild.SourceHashes.Find(SourceFile);
			FGuid FileId;
			if (FPaths::GetPath(SourceFile) != InAsset.Data.Paths.Meshes || !FPaths::GetExtension(SourceFile).Equals(TEXT("png"), ESearchCase::IgnoreCase) ||
				!FGuid::ParseExact(FPaths::GetBaseFilename(SourceFile), EGuidFormats::Digits, FileId) || !FileId.IsValid() || !ExpectedHash || ExpectedHash->IsEmpty())
			{
				OutReport = TEXT("A recorded icon source is missing, outside the old directory, or has changed: ") + SourceFile;
				return false;
			}
			FString Filename;
			if (!VoxelAssetIconSource::ResolveExisting(SourceFile, Filename) || FVoxelAssetBaker::FileHash(Filename) != *ExpectedHash)
			{
				OutReport = TEXT("A recorded icon source is missing or has changed: ") + SourceFile;
				return false;
			}
		}
		Journal->SetBoolField(TEXT("Complete"), false);
	}
	FString Id, SourceObject, OldDirectory, NewDirectory;
	const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
	const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
	bool bComplete = false;
	if (!Journal->TryGetStringField(TEXT("SourceId"), Id) || Id != InAsset.Data.Id.ToString(EGuidFormats::Digits) ||
		!Journal->TryGetStringField(TEXT("SourceObject"), SourceObject) || SourceObject != InAsset.GetPathName() ||
		!Journal->TryGetStringField(TEXT("OldDirectory"), OldDirectory) || !Journal->TryGetStringField(TEXT("NewDirectory"), NewDirectory) ||
		NewDirectory != InAsset.GetManagedRoot() / Id || !Journal->TryGetArrayField(TEXT("Assets"), Entries) || !Journal->TryGetArrayField(TEXT("Files"), Files) ||
		!Journal->TryGetBoolField(TEXT("Complete"), bComplete))
	{
		OutReport = TEXT("The relocation journal does not match the current source and mount: ") + JournalFile;
		return false;
	}
	if (bComplete)
	{
		if (InAsset.Data.Paths.Meshes != NewDirectory)
		{
			OutReport = TEXT("A completed journal belongs to an earlier relocation. Archive it before planning another: ") + JournalFile;
			return false;
		}
		OutReport = TEXT("This relocation journal is already complete: ") + JournalFile;
		return true;
	}
	const FString ExpectedSuffix = TEXT("/__ExternalAsset__/Voxels/") + Id;
	const FString OldMount = OldDirectory.EndsWith(ExpectedSuffix, ESearchCase::CaseSensitive) ? OldDirectory.LeftChop(ExpectedSuffix.Len()) : FString();
	const FVoxelAssetPaths& CurrentPaths = InAsset.Data.Paths;
	if (!OldMount.StartsWith(TEXT("/")) || OldMount.Len() < 2 || OldMount.Mid(1).Contains(TEXT("/")) ||
		(CurrentPaths.Meshes != OldDirectory && CurrentPaths.Meshes != NewDirectory) ||
		CurrentPaths.Materials != CurrentPaths.Meshes || CurrentPaths.Animations != CurrentPaths.Meshes || CurrentPaths.Textures != CurrentPaths.Meshes ||
		CurrentPaths.DataAssets != CurrentPaths.Meshes || CurrentPaths.IconSources != CurrentPaths.Meshes || !ValidateUniqueIdentity(InAsset, OutReport))
	{
		OutReport = TEXT("The source paths changed since relocation was planned. Inspect the journal: ") + JournalFile;
		return false;
	}
	auto WriteJournal = [&]() -> bool
	{
		FString Json;
		if (!FJsonSerializer::Serialize(Journal.ToSharedRef(), TJsonWriterFactory<>::Create(&Json)) || !IFileManager::Get().MakeDirectory(*FPaths::GetPath(JournalFile), true)) return false;
		FString Error;
		return FVoxelEditorAssetIO::SaveTextAtomically(Json, JournalFile, Error);
	};
	if (!WriteJournal())
	{
		OutReport = TEXT("Cannot write the relocation journal; no further assets were moved: ") + JournalFile;
		return false;
	}
	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TMap<FString, FString> RemappedPackages;
	int32 MovedCount = 0;
	for (const TSharedPtr<FJsonValue>& Value : *Entries)
	{
		const TSharedPtr<FJsonObject> Item = Value.IsValid() ? Value->AsObject() : nullptr;
		FString Old, NewPackage;
		bool bMoved = false;
		FGuid ProductId;
		if (!Item.IsValid() || !Item->TryGetStringField(TEXT("Old"), Old) || !Item->TryGetStringField(TEXT("NewPackage"), NewPackage) ||
			!Item->TryGetBoolField(TEXT("Moved"), bMoved) || FPaths::GetPath(FSoftObjectPath(Old).GetLongPackageName()) != OldDirectory ||
			FPaths::GetPath(NewPackage) != NewDirectory || FPackageName::GetLongPackageAssetName(NewPackage) != FSoftObjectPath(Old).GetAssetName() ||
			!FGuid::ParseExact(FPackageName::GetLongPackageAssetName(NewPackage), EGuidFormats::Digits, ProductId) || !ProductId.IsValid())
		{
			OutReport = TEXT("Invalid relocation entry; inspect the journal: ") + JournalFile;
			return false;
		}
		const FString NewObject = NewPackage + TEXT(".") + FPackageName::GetLongPackageAssetName(NewPackage);
		const FSoftObjectPath NewObjectPath(NewObject);
		UObject* Product = NewObjectPath.ResolveObject();
		if (!Product && FPackageName::DoesPackageExist(NewPackage))
		{
			Product = NewObjectPath.TryLoad();
		}
		TStrongObjectPtr<UObject> ProductGuard(Product);
		bool bMovedThisCall = false;
		if (Product && !bMoved && FSoftObjectPath(Old).TryLoad() != Product)
		{
			OutReport = TEXT("An unconfirmed destination already exists; inspect the journal before continuing: ") + JournalFile;
			return false;
		}
		if (!Product)
		{
			if (bMoved)
			{
				OutReport = TEXT("A previously moved product is missing; inspect the journal: ") + JournalFile;
				return false;
			}
			if (FindPackage(nullptr, *NewPackage) || FPackageName::DoesPackageExist(NewPackage))
			{
				OutReport = TEXT("The destination package exists without the expected product; inspect the journal: ") + JournalFile;
				return false;
			}
			if (!VoxelAssetRelocationPrivate::CheckDirtyReferencers(Registry, FName(*FSoftObjectPath(Old).GetLongPackageName()), OutReport))
			{
				OutReport += TEXT(" Journal: ") + JournalFile;
				return false;
			}
			Product = FSoftObjectPath(Old).TryLoad();
			ProductGuard.Reset(Product);
			if (!Product || Product->GetOutermost()->GetName() != FSoftObjectPath(Old).GetLongPackageName() || Product->GetOutermost()->IsDirty() ||
				!AssetTools.RenameAssets({FAssetRenameData(Product, NewDirectory, Product->GetName())}))
			{
				OutReport = TEXT("A product could not be moved; retry after inspecting the relocation journal: ") + JournalFile;
				return false;
			}
			bMovedThisCall = true;
		}
		if (bMovedThisCall && Product->GetOutermost()->IsDirty() && !FVoxelEditorAssetIO::Save(Product, OutReport))
		{
			OutReport += TEXT(" Inspect and save the moved product, then resume using the journal: ") + JournalFile;
			return false;
		}
		if (Product->GetOutermost()->GetName() != NewPackage || Product->GetOutermost()->IsDirty())
		{
			OutReport = TEXT("A moved product is missing, dirty, or in an unexpected package; inspect the journal: ") + JournalFile;
			return false;
		}
		RemappedPackages.Add(FSoftObjectPath(Old).GetLongPackageName(), NewPackage);
		Item->SetBoolField(TEXT("Moved"), true);
		if (!WriteJournal())
		{
			OutReport = TEXT("A product moved but the journal could not be updated; inspect before retrying: ") + JournalFile;
			return false;
		}
		++MovedCount;
#if WITH_DEV_AUTOMATION_TESTS
		if (VoxelAssetRelocationPrivate::FailAfterAssetMoves == MovedCount)
		{
			OutReport = TEXT("Injected relocation interruption. Journal: ") + JournalFile;
			return false;
		}
#endif
	}
	TMap<FString, FString> RemappedFiles;
	for (const TSharedPtr<FJsonValue>& Value : *Files)
	{
		const TSharedPtr<FJsonObject> Item = Value.IsValid() ? Value->AsObject() : nullptr;
		FString Old, New, Hash;
		bool bMoved = false;
		FGuid FileId;
		if (!Item.IsValid() || !Item->TryGetStringField(TEXT("Old"), Old) || !Item->TryGetStringField(TEXT("New"), New) ||
			!Item->TryGetStringField(TEXT("Hash"), Hash) || Hash.IsEmpty() || !Item->TryGetBoolField(TEXT("Moved"), bMoved) ||
			FPaths::GetPath(Old) != OldDirectory || FPaths::GetPath(New) != NewDirectory || FPaths::GetCleanFilename(Old) != FPaths::GetCleanFilename(New) ||
			!FPaths::GetExtension(Old).Equals(TEXT("png"), ESearchCase::IgnoreCase) || !FGuid::ParseExact(FPaths::GetBaseFilename(Old), EGuidFormats::Digits, FileId) || !FileId.IsValid())
		{
			OutReport = TEXT("Invalid source-file relocation entry; inspect the journal: ") + JournalFile;
			return false;
		}
		FString OldFile;
		FString NewFile;
		if (!VoxelAssetIconSource::ResolveExisting(Old, OldFile) || !VoxelAssetIconSource::Resolve(New, NewFile))
		{
			OutReport = TEXT("An icon source path cannot be resolved; inspect the journal: ") + JournalFile;
			return false;
		}
		const bool bOldExists = IFileManager::Get().FileExists(*OldFile);
		const bool bNewExists = IFileManager::Get().FileExists(*NewFile);
		if (bOldExists && !bNewExists && !bMoved)
		{
			if (FVoxelAssetBaker::FileHash(OldFile) != Hash || !IFileManager::Get().MakeDirectory(*FPaths::GetPath(NewFile), true) || !IFileManager::Get().Move(*NewFile, *OldFile, false))
			{
				OutReport = TEXT("An icon source could not be verified or moved; inspect the journal: ") + JournalFile;
				return false;
			}
		}
		else if (bOldExists || !bNewExists || FVoxelAssetBaker::FileHash(NewFile) != Hash)
		{
			OutReport = TEXT("An icon source has conflicting or unexpected contents; inspect the journal: ") + JournalFile;
			return false;
		}
		if (FVoxelAssetBaker::FileHash(NewFile) != Hash)
		{
			OutReport = TEXT("A relocated icon source failed hash verification; inspect the journal: ") + JournalFile;
			return false;
		}
		RemappedFiles.Add(Old, New);
		Item->SetBoolField(TEXT("Moved"), true);
		if (!WriteJournal())
		{
			OutReport = TEXT("An icon source moved but the journal could not be updated: ") + JournalFile;
			return false;
		}
	}
	FVoxelAssetBuild UpdatedBuild = InAsset.LastBuild;
	TArray<FVoxelAssetProduct*> RecordedProducts;
	for (FVoxelAssetProduct& Product : UpdatedBuild.Products) RecordedProducts.Add(&Product);
	for (FVoxelAssetProduct& Product : UpdatedBuild.RetiredProducts) RecordedProducts.Add(&Product);
	for (FVoxelAssetProduct* ProductPtr : RecordedProducts)
	{
		FVoxelAssetProduct& Product = *ProductPtr;
		const FString OldPackage = Product.Asset.GetLongPackageName();
		if (const FString* NewPackage = RemappedPackages.Find(OldPackage))
		{
			Product.Asset = FSoftObjectPath(*NewPackage + TEXT(".") + FPackageName::GetLongPackageAssetName(*NewPackage));
		}
		if (!Product.PackageHash.IsEmpty())
		{
			if (FPaths::GetPath(Product.Asset.GetLongPackageName()) != NewDirectory || (Product.PackageHash = FVoxelAssetBaker::PackageHash(Product.Asset.GetLongPackageName())).IsEmpty())
			{
				OutReport = TEXT("A generated build product is missing from the relocated directory; inspect the journal: ") + JournalFile;
				return false;
			}
		}
	}
	for (FString& SourceFile : UpdatedBuild.SourceFiles)
	{
		if (const FString* NewFile = RemappedFiles.Find(SourceFile))
		{
			const FString* Hash = UpdatedBuild.SourceHashes.Find(SourceFile);
			FString Filename;
			if (!Hash || !VoxelAssetIconSource::ResolveExisting(*NewFile, Filename) || *Hash != FVoxelAssetBaker::FileHash(Filename))
			{
				OutReport = TEXT("A build source file does not match its saved hash; inspect the journal: ") + JournalFile;
				return false;
			}
			const FString PreservedHash = *Hash;
			UpdatedBuild.SourceHashes.Remove(SourceFile);
			SourceFile = *NewFile;
			UpdatedBuild.SourceHashes.Add(SourceFile, PreservedHash);
		}
		const FString* FinalHash = UpdatedBuild.SourceHashes.Find(SourceFile);
		FString Filename;
		if (FPaths::GetPath(SourceFile) != NewDirectory || !FinalHash || FinalHash->IsEmpty() ||
			!VoxelAssetIconSource::ResolveExisting(SourceFile, Filename) || FVoxelAssetBaker::FileHash(Filename) != *FinalHash)
		{
			OutReport = TEXT("A build source file was not included in the relocation journal: ") + SourceFile;
			return false;
		}
	}
	const bool bBuildMatchesSource = UpdatedBuild.Id.IsValid() && UpdatedBuild.SourceHash == FVoxelAssetBaker::SourceFingerprint(InAsset);
	InAsset.Modify();
	InAsset.SetManagedPaths(InAsset.Data);
	if (bBuildMatchesSource)
	{
		UpdatedBuild.SourceHash = FVoxelAssetBaker::SourceFingerprint(InAsset);
	}
	InAsset.LastBuild = MoveTemp(UpdatedBuild);
	InAsset.Revision = FGuid::NewGuid();
	InAsset.PostEditChange();
	if (!FVoxelEditorAssetIO::Save(&InAsset, OutReport))
	{
		OutReport += TEXT(" Products moved; save the dirty source or retry using journal: ") + JournalFile;
		return false;
	}
	Journal->SetBoolField(TEXT("Complete"), true);
	if (!WriteJournal())
	{
		OutReport = TEXT("Assets and source were saved, but the journal could not be finalized: ") + JournalFile;
		return false;
	}
	OutReport = TEXT("Relocated managed assets and saved the source. Journal: ") + JournalFile;
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetRelocationResumeTest, "WHFramework.VoxelAsset.Relocation.ResumeAndManifest", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetRelocationResumeTest::RunTest(const FString& Parameters)
{
	const FString Unique = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString SourceName = TEXT("VA_") + Unique;
	const FString SourcePackageName = TEXT("/Game/DataAssets/Voxel/Asset/Automation/") + SourceName;
	const FString SourceFilename = FPackageName::LongPackageNameToFilename(SourcePackageName, FPackageName::GetAssetPackageExtension());
	bool bSourceExists = FPackageName::DoesPackageExist(SourcePackageName) || FindPackage(nullptr, *SourcePackageName) != nullptr;
	for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")}) bSourceExists |= IFileManager::Get().FileExists(*FPaths::ChangeExtension(SourceFilename, Extension));
	if (!TestFalse(TEXT("The unique source package and sidecars do not exist"), bSourceExists)) return false;
	UPackage* SourcePackage = CreatePackage(*SourcePackageName);
	UVoxelAsset* Source = NewObject<UVoxelAsset>(SourcePackage, *SourceName, RF_Public | RF_Standalone | RF_Transactional);
	TStrongObjectPtr<UVoxelAsset> SourceGuard(Source);
	Source->InitializeNewAsset();
	const FString Id = Source->Data.Id.ToString(EGuidFormats::Digits);
	const FString OldDirectory = TEXT("/WHFramework/__ExternalAsset__/Voxels/") + Id;
	const FString NewDirectory = Source->GetManagedRoot() / Id;
	const FString JournalDirectory = FPaths::ProjectSavedDir() / TEXT("Voxels") / Id;
	if (!TestFalse(TEXT("The unique fixture directories do not exist"), IFileManager::Get().DirectoryExists(*FPackageName::LongPackageNameToFilename(OldDirectory)) ||
		IFileManager::Get().DirectoryExists(*FPackageName::LongPackageNameToFilename(NewDirectory)) || IFileManager::Get().DirectoryExists(*JournalDirectory))) return false;
	Source->Data.Paths.Meshes = OldDirectory;
	Source->Data.Paths.Materials = OldDirectory;
	Source->Data.Paths.Animations = OldDirectory;
	Source->Data.Paths.Textures = OldDirectory;
	Source->Data.Paths.DataAssets = OldDirectory;
	Source->Data.Paths.IconSources = OldDirectory;
	TArray<UTexture2D*> Textures;
	TArray<FString> PackageNames;
	const FString ImageName = FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".png");
	const FString OldImage = OldDirectory / ImageName;
	const FString NewImage = NewDirectory / ImageName;
	const FString OldImageFile = FPackageName::LongPackageNameToFilename(FPaths::ChangeExtension(OldImage, TEXT("")), TEXT(".png"));
	FString NewImageFile;
	if (!TestTrue(TEXT("The new icon source resolves outside Content"), VoxelAssetIconSource::Resolve(NewImage, NewImageFile))) return false;
	FAssetRegistryModule::AssetCreated(Source);
	ON_SCOPE_EXIT
	{
		VoxelAssetRelocationPrivate::FailAfterAssetMoves = INDEX_NONE;
		Source->Data.Id.Invalidate();
		TArray<UObject*> DeletedAssets;
		DeletedAssets.Add(Source);
		for (UTexture2D* Texture : Textures) if (IsValid(Texture)) DeletedAssets.Add(Texture);
		for (const FString& Package : PackageNames)
		{
			if (UPackage* OldPackage = FindPackage(nullptr, *(OldDirectory / Package)))
			{
				if (UObjectRedirector* Redirector = FindObject<UObjectRedirector>(OldPackage, *Package))
				{
					DeletedAssets.Add(Redirector);
				}
			}
			for (const FString& Directory : {OldDirectory, NewDirectory})
			{
				const FString PackagePath = Directory / Package;
				const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
				IFileManager::Get().Delete(*Filename, false, true);
				for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")}) IFileManager::Get().Delete(*FPaths::ChangeExtension(Filename, Extension), false, true);
			}
		}
		IFileManager::Get().Delete(*SourceFilename, false, true);
		for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
		{
			IFileManager::Get().Delete(*FPaths::ChangeExtension(SourceFilename, Extension), false, true);
		}
		IFileManager::Get().Delete(*OldImageFile, false, true);
		IFileManager::Get().Delete(*NewImageFile, false, true);
		IFileManager::Get().Delete(*(JournalDirectory / TEXT("Relocation.json")), false, true);
		for (UObject* DeletedAsset : DeletedAssets)
		{
			FAssetRegistryModule::AssetDeleted(DeletedAsset);
			DeletedAsset->ClearFlags(RF_Public | RF_Standalone);
		}
		IFileManager::Get().DeleteDirectory(*FPackageName::LongPackageNameToFilename(OldDirectory), false, false);
		IFileManager::Get().DeleteDirectory(*FPackageName::LongPackageNameToFilename(NewDirectory), false, false);
		IFileManager::Get().DeleteDirectory(*JournalDirectory, false, false);
	};
	FString Error;
	Source->LastBuild.Id = FGuid::NewGuid();
	Source->LastBuild.SourceId = Source->Data.Id;
	Source->LastBuild.SourceHash = FVoxelAssetEditing::Fingerprint(Source->Data);
	Source->LastBuild.bSaved = true;
	for (int32 Index = 0; Index < 2; ++Index)
	{
		const FString Name = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		PackageNames.Add(Name);
		UPackage* Package = CreatePackage(*(OldDirectory / Name));
		UTexture2D* Texture = NewObject<UTexture2D>(Package, *Name, RF_Public | RF_Standalone | RF_Transactional);
		Textures.Add(Texture);
		FAssetRegistryModule::AssetCreated(Texture);
		if (!TestTrue(TEXT("Save a test product"), FVoxelEditorAssetIO::Save(Texture, Error))) return false;
		FVoxelAssetProduct& Product = Source->LastBuild.Products.AddDefaulted_GetRef();
		Product.Source = FGuid::NewGuid();
		Product.Kind = TEXT("Icon");
		Product.Asset = FSoftObjectPath(Texture);
		Product.PackageHash = FVoxelAssetBaker::PackageHash(Package->GetName());
	}
	const TArray<uint8> ImageBytes{1, 2, 3, 4};
	if (!TestTrue(TEXT("Create the test image directory"), IFileManager::Get().MakeDirectory(*FPaths::GetPath(OldImageFile), true)) ||
		!TestTrue(TEXT("Save test image bytes"), FFileHelper::SaveArrayToFile(ImageBytes, *OldImageFile))) return false;
	Source->LastBuild.SourceFiles.Add(OldImage);
	Source->LastBuild.SourceHashes.Add(OldImage, FVoxelAssetBaker::FileHash(OldImageFile));
	if (!TestTrue(TEXT("Save the source fixture"), FVoxelEditorAssetIO::Save(Source, Error))) return false;
	VoxelAssetRelocationPrivate::FailAfterAssetMoves = 1;
	const bool bInterrupted = !FVoxelAssetEditing::ExecuteManagedRelocation(*Source, Error);
	if (!bInterrupted || !Error.StartsWith(TEXT("Injected relocation interruption.")))
	{
		AddError(TEXT("Relocation did not reach the injected interruption: ") + Error);
		return false;
	}
	if (!TestTrue(TEXT("The recovery journal remains on disk"), IFileManager::Get().FileExists(*(JournalDirectory / TEXT("Relocation.json")))))
	{
		AddError(TEXT("Interruption report: ") + Error);
		return false;
	}
	VoxelAssetRelocationPrivate::FailAfterAssetMoves = INDEX_NONE;
	if (SourcePackage->IsDirty() && !TestTrue(TEXT("Save source references before resuming"), FVoxelEditorAssetIO::Save(Source, Error))) return false;
	if (!FVoxelAssetEditing::ExecuteManagedRelocation(*Source, Error))
	{
		AddError(TEXT("Relocation failed to resume: ") + Error);
		return false;
	}
	if (!FVoxelAssetEditing::ValidateManagedPaths(*Source, Error)) AddError(TEXT("Relocated paths are invalid: ") + Error);
	if (!FVoxelAssetBaker::ValidateProducts(Source->LastBuild, Error, Source)) AddError(TEXT("Relocated manifest is invalid: ") + Error);
	TestTrue(TEXT("Icon source moved"), IFileManager::Get().FileExists(*NewImageFile));
	TestFalse(TEXT("Original icon source was removed by the move"), IFileManager::Get().FileExists(*OldImageFile));
	TestEqual(TEXT("Manifest points at the new icon source"), Source->LastBuild.SourceFiles[0], NewImage);
	TestEqual(TEXT("Manifest fingerprint matches relocated paths"), Source->LastBuild.SourceHash, FVoxelAssetEditing::Fingerprint(Source->Data));
	if (!FVoxelAssetEditing::ExecuteManagedRelocation(*Source, Error)) AddError(TEXT("Repeating relocation failed: ") + Error);
	return true;
}
#endif
