#include "Common/Asset/AssetBuildFileBackup.h"
#include "Voxel/Authoring/VoxelAssetIconSource.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "JsonObjectConverter.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace
{
bool CollectBackupFiles(const UObject& Owner, const FString& ManagedPackageDirectory, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, TArray<FString>& OutFiles, FString& OutError)
{
	if (!FPackageName::IsValidLongPackageName(ManagedPackageDirectory))
	{
		OutError = TEXT("The managed build directory is invalid.");
		return false;
	}
	TSet<FString> Filenames;
	auto AddPackage = [&Filenames, &OutError](const FString& PackageName)
	{
		if (!FAssetBuildFileBackup::AddPackageFiles(PackageName, Filenames))
		{
			OutError = TEXT("Cannot resolve a build package filename: ") + PackageName;
			return false;
		}
		return true;
	};
	if (!AddPackage(Owner.GetOutermost()->GetName())) return false;
	for (const FVoxelAssetBuild* Build : {&Previous, &Staged})
	{
		TArray<FVoxelAssetProduct> Products = Build->Products;
		Products.Append(Build->RetiredProducts);
		for (const FVoxelAssetProduct& Product : Products)
		{
			if (Product.PackageHash.IsEmpty()) continue;
			const FString PackageName = Product.Asset.GetLongPackageName();
			const FString AssetName = FPackageName::GetLongPackageAssetName(PackageName);
			FGuid ProductId;
			if (FPaths::GetPath(PackageName) != ManagedPackageDirectory || !FPackageName::IsValidLongPackageName(PackageName) ||
				!FGuid::ParseExact(AssetName, EGuidFormats::Digits, ProductId) || !ProductId.IsValid() ||
				Product.Asset.GetAssetName() != AssetName || !Product.Asset.GetSubPathString().IsEmpty() || !AddPackage(PackageName))
			{
				if (OutError.IsEmpty()) OutError = TEXT("A build product is outside the owning managed directory.");
				return false;
			}
		}
		for (const FString& SourceFile : Build->SourceFiles)
		{
			FString Filename;
			FString LegacyFilename;
			FString FormerAssetsFilename;
			FGuid FileId;
			if (FPaths::GetPath(SourceFile) != ManagedPackageDirectory || !FGuid::ParseExact(FPaths::GetBaseFilename(SourceFile), EGuidFormats::Digits, FileId) || !FileId.IsValid() ||
				!FPaths::GetExtension(SourceFile).Equals(TEXT("png"), ESearchCase::IgnoreCase) ||
				!VoxelAssetIconSource::Resolve(SourceFile, Filename) ||
				!VoxelAssetIconSource::ResolveFormerAssets(SourceFile, FormerAssetsFilename) ||
				!FPackageName::TryConvertLongPackageNameToFilename(FPaths::ChangeExtension(SourceFile, TEXT("")), LegacyFilename, TEXT(".png")))
			{
				OutError = TEXT("A build source file is outside the owning managed directory.");
				return false;
			}
			Filenames.Add(FPaths::ConvertRelativePathToFull(Filename));
			Filenames.Add(FPaths::ConvertRelativePathToFull(FormerAssetsFilename));
			Filenames.Add(FPaths::ConvertRelativePathToFull(LegacyFilename));
		}
	}
	OutFiles = Filenames.Array();
	OutFiles.Sort();
	return true;
}
}

bool FAssetBuildFileBackup::AddPackageFiles(const FString& PackageName, TSet<FString>& OutFiles)
{
	FString Filename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(PackageName, Filename, FPackageName::GetAssetPackageExtension())) return false;
	OutFiles.Add(FPaths::ConvertRelativePathToFull(Filename));
	for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
	{
		OutFiles.Add(FPaths::ConvertRelativePathToFull(FPaths::ChangeExtension(Filename, Extension)));
	}
	return true;
}

bool FAssetBuildFileBackup::CheckNoPending(const UVoxelAsset& Owner, FString& OutError)
{
	return CheckNoPending(Owner.Data.Id, TEXT("Voxels"), OutError);
}

bool FAssetBuildFileBackup::CheckNoPending(const FGuid& SourceId, const FString& AssetFamily, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || !SourceId.IsValid())
	{
		OutError = TEXT("A valid source is required to inspect build recovery records.");
		return false;
	}
	const FString Base = FPaths::ProjectSavedDir() / AssetFamily / SourceId.ToString(EGuidFormats::Digits) / TEXT("Transactions");
	TArray<FString> Directories;
	IFileManager::Get().FindFiles(Directories, *(Base / TEXT("*")), false, true);
	Directories.Sort();
	for (const FString& Directory : Directories)
	{
		FGuid BuildId;
		if (!FGuid::ParseExact(Directory, EGuidFormats::Digits, BuildId) || !BuildId.IsValid()) continue;
		const FString Filename = Base / Directory / TEXT("Journal.json");
		if (!IFileManager::Get().FileExists(*Filename)) continue;
		const int64 Size = IFileManager::Get().FileSize(*Filename);
		FString Json, State;
		TSharedPtr<FJsonObject> Journal;
		if (Size <= 0 || Size > 16 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Filename) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid() ||
			!Journal->TryGetStringField(TEXT("State"), State) || (State != TEXT("Prepared") && State != TEXT("Committed") && State != TEXT("RolledBack")))
		{
			OutError = TEXT("A build recovery journal is invalid and must be inspected before building: ") + Filename;
			return false;
		}
		if (State == TEXT("Prepared"))
		{
			OutError = TEXT("An interrupted build requires recovery before another build: ") + Filename;
			return false;
		}
	}
	return true;
}

bool FAssetBuildFileBackup::Capture(const UVoxelAsset& Owner, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FString& OutError)
{
	return Capture(Owner, Owner.GetManagedRoot() / Owner.Data.Id.ToString(EGuidFormats::Digits), Owner.Data.Id,
		TEXT("Voxels"), Previous, Staged, OutError);
}

bool FAssetBuildFileBackup::Capture(const UObject& Owner, const FString& ManagedPackageDirectory, const FGuid& SourceId,
	const FString& AssetFamily, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FString& OutError)
{
	OutError.Reset();
	if (!JournalFilename.IsEmpty() || !IsInGameThread() || !SourceId.IsValid() || !Staged.Id.IsValid() || !Staged.bSaved ||
		Previous.Products.Num() + Previous.RetiredProducts.Num() > 4096 || Staged.Products.Num() + Staged.RetiredProducts.Num() > 4096 || Previous.SourceFiles.Num() > 128 || Staged.SourceFiles.Num() > 128 ||
		Staged.SourceId != SourceId || (Previous.SourceId.IsValid() && Previous.SourceId != SourceId))
	{
		OutError = TEXT("A build backup requires fresh matching source and build identities on the game thread.");
		return false;
	}
	TArray<FString> Ordered;
	if (!CollectBackupFiles(Owner, ManagedPackageDirectory, Previous, Staged, Ordered, OutError)) return false;
	const FString Directory = FPaths::ProjectSavedDir() / AssetFamily / SourceId.ToString(EGuidFormats::Digits) / TEXT("Transactions") / Staged.Id.ToString(EGuidFormats::Digits);
	if (IFileManager::Get().DirectoryExists(*Directory) || !IFileManager::Get().MakeDirectory(*Directory, true))
	{
		OutError = TEXT("The build backup directory already exists or cannot be created: ") + Directory;
		return false;
	}
	TArray<TSharedPtr<FJsonValue>> Files;
	TArray<FEntry> CapturedEntries;
	for (int32 Index = 0; Index < Ordered.Num(); ++Index)
	{
		const FString& Filename = Ordered[Index];
		const bool bExists = IFileManager::Get().FileExists(*Filename);
		const FString Hash = bExists ? FVoxelAssetBaker::FileHash(Filename) : FString();
		const FString BackupName = FString::Printf(TEXT("%06d.bin"), Index);
		if (bExists && (Hash.IsEmpty() || IFileManager::Get().Copy(*(Directory / BackupName), *Filename, false, true) != COPY_OK ||
			FVoxelAssetBaker::FileHash(Directory / BackupName) != Hash || FVoxelAssetBaker::FileHash(Filename) != Hash))
		{
			OutError = TEXT("A build file could not be backed up consistently: ") + Filename;
			return false;
		}
		TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("Filename"), Filename);
		Entry->SetBoolField(TEXT("Existed"), bExists);
		Entry->SetStringField(TEXT("Hash"), Hash);
		Entry->SetStringField(TEXT("Backup"), bExists ? BackupName : FString());
		Files.Add(MakeShared<FJsonValueObject>(Entry));
		FEntry& Captured = CapturedEntries.AddDefaulted_GetRef();
		Captured.Filename = Filename;
		Captured.BackupFilename = bExists ? Directory / BackupName : FString();
		Captured.Hash = Hash;
		Captured.bExisted = bExists;
	}
	TSharedRef<FJsonObject> Journal = MakeShared<FJsonObject>();
	Journal->SetNumberField(TEXT("Version"), 1);
	Journal->SetStringField(TEXT("SourceId"), SourceId.ToString(EGuidFormats::Digits));
	Journal->SetStringField(TEXT("BuildId"), Staged.Id.ToString(EGuidFormats::Digits));
	Journal->SetStringField(TEXT("SourceObject"), Owner.GetPathName());
	Journal->SetStringField(TEXT("ManagedDirectory"), ManagedPackageDirectory);
	Journal->SetStringField(TEXT("State"), TEXT("Prepared"));
	TSharedRef<FJsonObject> PreviousObject = MakeShared<FJsonObject>();
	TSharedRef<FJsonObject> StagedObject = MakeShared<FJsonObject>();
	if (!FJsonObjectConverter::UStructToJsonObject(FVoxelAssetBuild::StaticStruct(), &Previous, PreviousObject, 0, 0) ||
		!FJsonObjectConverter::UStructToJsonObject(FVoxelAssetBuild::StaticStruct(), &Staged, StagedObject, 0, 0))
	{
		OutError = TEXT("Cannot serialize the build manifests for recovery.");
		return false;
	}
	Journal->SetObjectField(TEXT("PreviousBuild"), PreviousObject);
	Journal->SetObjectField(TEXT("StagedBuild"), StagedObject);
	Journal->SetArrayField(TEXT("Files"), Files);
	Journal->SetArrayField(TEXT("ExpectedCurrent"), TArray<TSharedPtr<FJsonValue>>());
	FString Json;
	const FString Filename = Directory / TEXT("Journal.json");
	if (!FJsonSerializer::Serialize(Journal, TJsonWriterFactory<>::Create(&Json)) || !FVoxelEditorAssetIO::SaveTextAtomically(Json, Filename, OutError))
	{
		if (OutError.IsEmpty()) OutError = TEXT("Cannot write the build backup journal.");
		return false;
	}
	JournalFilename = Filename;
	Entries = MoveTemp(CapturedEntries);
	return true;
}

bool FAssetBuildFileBackup::Open(const UVoxelAsset& Owner, const FGuid& BuildId, FVoxelAssetBuild& OutPrevious, FVoxelAssetBuild& OutStaged, FString& OutError)
{
	OutPrevious = FVoxelAssetBuild();
	OutStaged = FVoxelAssetBuild();
	OutError.Reset();
	if (!BuildId.IsValid() || !Owner.Data.Id.IsValid())
	{
		OutError = TEXT("A source and build identity are required to read the backup.");
		return false;
	}
	const FString Filename = FPaths::ProjectSavedDir() / TEXT("Voxels") / Owner.Data.Id.ToString(EGuidFormats::Digits) / TEXT("Transactions") / BuildId.ToString(EGuidFormats::Digits) / TEXT("Journal.json");
	const int64 Size = IFileManager::Get().FileSize(*Filename);
	FString Json;
	TSharedPtr<FJsonObject> Journal;
	const TSharedPtr<FJsonObject>* PreviousObject = nullptr;
	const TSharedPtr<FJsonObject>* StagedObject = nullptr;
	FVoxelAssetBuild Previous;
	FVoxelAssetBuild Staged;
	if (Size <= 0 || Size > 16 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Filename) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid() ||
		!Journal->TryGetObjectField(TEXT("PreviousBuild"), PreviousObject) || !PreviousObject || !PreviousObject->IsValid() ||
		!Journal->TryGetObjectField(TEXT("StagedBuild"), StagedObject) || !StagedObject || !StagedObject->IsValid() ||
		!FJsonObjectConverter::JsonObjectToUStruct(PreviousObject->ToSharedRef(), FVoxelAssetBuild::StaticStruct(), &Previous, 0, 0) ||
		!FJsonObjectConverter::JsonObjectToUStruct(StagedObject->ToSharedRef(), FVoxelAssetBuild::StaticStruct(), &Staged, 0, 0) || Staged.Id != BuildId)
	{
		OutError = TEXT("The build recovery manifests could not be read.");
		return false;
	}
	if (!Open(Owner, Previous, Staged, OutError)) return false;
	OutPrevious = MoveTemp(Previous);
	OutStaged = MoveTemp(Staged);
	return true;
}

bool FAssetBuildFileBackup::Open(const UVoxelAsset& Owner, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FString& OutError)
{
	OutError.Reset();
	if (!JournalFilename.IsEmpty() || !IsInGameThread() || !Owner.Data.Id.IsValid() || !Staged.Id.IsValid() || !Staged.bSaved ||
		Staged.SourceId != Owner.Data.Id || (Previous.SourceId.IsValid() && Previous.SourceId != Owner.Data.Id) ||
		Previous.Products.Num() > 4096 || Staged.Products.Num() > 4096 || Previous.SourceFiles.Num() > 128 || Staged.SourceFiles.Num() > 128)
	{
		OutError = TEXT("Invalid identities for opening a build backup.");
		return false;
	}
	TArray<FString> ExpectedFiles;
	if (!CollectBackupFiles(Owner, Owner.GetManagedRoot() / Owner.Data.Id.ToString(EGuidFormats::Digits), Previous, Staged, ExpectedFiles, OutError)) return false;
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Voxels") / Owner.Data.Id.ToString(EGuidFormats::Digits) / TEXT("Transactions") / Staged.Id.ToString(EGuidFormats::Digits);
	const FString Filename = Directory / TEXT("Journal.json");
	FString Json;
	TSharedPtr<FJsonObject> Journal;
	const int64 Size = IFileManager::Get().FileSize(*Filename);
	if (Size <= 0 || Size > 16 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Filename) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid())
	{
		OutError = TEXT("Cannot read the prepared build backup journal.");
		return false;
	}
	double Version = 0;
	FString SourceId, BuildId, SourceObject, ManagedDirectory, State;
	const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
	if (!Journal->TryGetNumberField(TEXT("Version"), Version) || Version != 1 ||
		!Journal->TryGetStringField(TEXT("SourceId"), SourceId) || SourceId != Owner.Data.Id.ToString(EGuidFormats::Digits) ||
		!Journal->TryGetStringField(TEXT("BuildId"), BuildId) || BuildId != Staged.Id.ToString(EGuidFormats::Digits) ||
		!Journal->TryGetStringField(TEXT("SourceObject"), SourceObject) || SourceObject != Owner.GetPathName() ||
		!Journal->TryGetStringField(TEXT("ManagedDirectory"), ManagedDirectory) || ManagedDirectory != (Owner.GetManagedRoot() / Owner.Data.Id.ToString(EGuidFormats::Digits)) ||
		!Journal->TryGetStringField(TEXT("State"), State) || State != TEXT("Prepared") ||
		!Journal->TryGetArrayField(TEXT("Files"), Files) || Files->Num() != ExpectedFiles.Num())
	{
		OutError = TEXT("The build backup journal does not match the source and manifests.");
		return false;
	}
	TArray<FEntry> Loaded;
	for (int32 Index = 0; Index < Files->Num(); ++Index)
	{
		const TSharedPtr<FJsonObject>* Item = nullptr;
		FString Path, Hash, Backup;
		bool bExisted = false;
		if (!(*Files)[Index].IsValid() || !(*Files)[Index]->TryGetObject(Item) || !Item || !Item->IsValid() ||
			!(*Item)->TryGetStringField(TEXT("Filename"), Path) || Path != ExpectedFiles[Index] ||
			!(*Item)->TryGetBoolField(TEXT("Existed"), bExisted) ||
			!(*Item)->TryGetStringField(TEXT("Hash"), Hash) || !(*Item)->TryGetStringField(TEXT("Backup"), Backup) ||
			(bExisted ? (Hash.IsEmpty() || Backup != FString::Printf(TEXT("%06d.bin"), Index) || FVoxelAssetBaker::FileHash(Directory / Backup) != Hash) : (!Hash.IsEmpty() || !Backup.IsEmpty())))
		{
			OutError = TEXT("The build backup journal contains an invalid entry.");
			return false;
		}
		FEntry& Entry = Loaded.AddDefaulted_GetRef();
		Entry.Filename = Path;
		Entry.BackupFilename = bExisted ? Directory / Backup : FString();
		Entry.Hash = Hash;
		Entry.bExisted = bExisted;
	}
	Entries = MoveTemp(Loaded);
	JournalFilename = Filename;
	return true;
}

bool FAssetBuildFileBackup::MarkCommitted(FString& OutError)
{
	return Finalize(TEXT("Committed"), OutError);
}

bool FAssetBuildFileBackup::MarkRolledBack(FString& OutError)
{
	return Finalize(TEXT("RolledBack"), OutError);
}

void FAssetBuildFileBackup::DiscardFinalized()
{
	if (!bFinalized) return;
	IFileManager& Files = IFileManager::Get();
	for (const FEntry& Entry : Entries)
	{
		if (!Entry.BackupFilename.IsEmpty()) Files.Delete(*Entry.BackupFilename, false, false, true);
	}
	Files.Delete(*JournalFilename, false, false, true);
	Files.DeleteDirectory(*FPaths::GetPath(JournalFilename), false, false);
}

bool FAssetBuildFileBackup::Finalize(const FString& FinalState, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || JournalFilename.IsEmpty() || Entries.IsEmpty() || bFinalized)
	{
		OutError = TEXT("A prepared build backup is required on the game thread.");
		return false;
	}
	FString Json;
	TSharedPtr<FJsonObject> Journal;
	FString State;
	if (!FFileHelper::LoadFileToString(Json, *JournalFilename) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid() ||
		!Journal->TryGetStringField(TEXT("State"), State) || State != TEXT("Prepared"))
	{
		OutError = TEXT("The build backup journal is not prepared.");
		return false;
	}
	Journal->SetStringField(TEXT("State"), FinalState);
	Json.Reset();
	if (!FJsonSerializer::Serialize(Journal.ToSharedRef(), TJsonWriterFactory<>::Create(&Json)) ||
		!FVoxelEditorAssetIO::SaveTextAtomically(Json, JournalFilename, OutError))
	{
		if (OutError.IsEmpty()) OutError = TEXT("Cannot mark the build journal committed.");
		return false;
	}
	bFinalized = true;
	return true;
}

bool FAssetBuildFileBackup::Checkpoint(const TSet<FString>& TouchedFiles, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || JournalFilename.IsEmpty() || Entries.IsEmpty() || bFinalized)
	{
		OutError = TEXT("A prepared file backup is required to record a checkpoint.");
		return false;
	}
	TArray<TSharedPtr<FJsonValue>> Expected;
	for (const FEntry& Entry : Entries)
	{
		if (!TouchedFiles.Contains(Entry.Filename)) continue;
		const FString Hash = IFileManager::Get().FileExists(*Entry.Filename) ? FVoxelAssetBaker::FileHash(Entry.Filename) : TEXT("Absent");
		if (Hash.IsEmpty())
		{
			OutError = TEXT("Cannot hash a file at the build checkpoint: ") + Entry.Filename;
			return false;
		}
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetStringField(TEXT("Filename"), Entry.Filename);
		Item->SetStringField(TEXT("Hash"), Hash);
		Expected.Add(MakeShared<FJsonValueObject>(Item));
	}
	if (Expected.Num() != TouchedFiles.Num())
	{
		OutError = TEXT("A checkpoint file is outside the prepared build backup.");
		return false;
	}
	FString Json;
	FString State;
	TSharedPtr<FJsonObject> Journal;
	if (!FFileHelper::LoadFileToString(Json, *JournalFilename) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid() ||
		!Journal->TryGetStringField(TEXT("State"), State) || State != TEXT("Prepared"))
	{
		OutError = TEXT("The build journal is not prepared for a checkpoint.");
		return false;
	}
	Journal->SetArrayField(TEXT("ExpectedCurrent"), Expected);
	Json.Reset();
	if (!FJsonSerializer::Serialize(Journal.ToSharedRef(), TJsonWriterFactory<>::Create(&Json)) ||
		!FVoxelEditorAssetIO::SaveTextAtomically(Json, JournalFilename, OutError))
	{
		if (OutError.IsEmpty()) OutError = TEXT("Cannot write the build checkpoint.");
		return false;
	}
	return true;
}

bool FAssetBuildFileBackup::ReadCheckpoint(TMap<FString, FString>& OutExpected, FString& OutError) const
{
	OutExpected.Reset();
	OutError.Reset();
	if (!IsInGameThread() || JournalFilename.IsEmpty() || Entries.IsEmpty() || bFinalized)
	{
		OutError = TEXT("A prepared file backup is required to read a checkpoint.");
		return false;
	}
	FString Json;
	FString State;
	TSharedPtr<FJsonObject> Journal;
	const TArray<TSharedPtr<FJsonValue>>* Expected = nullptr;
	if (!FFileHelper::LoadFileToString(Json, *JournalFilename) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal.IsValid() ||
		!Journal->TryGetStringField(TEXT("State"), State) || State != TEXT("Prepared") ||
		!Journal->TryGetArrayField(TEXT("ExpectedCurrent"), Expected) || Expected->Num() > Entries.Num())
	{
		OutError = TEXT("The prepared build checkpoint is invalid.");
		return false;
	}
	TSet<FString> Allowed;
	for (const FEntry& Entry : Entries) Allowed.Add(Entry.Filename);
	TMap<FString, FString> Result;
	for (const TSharedPtr<FJsonValue>& Value : *Expected)
	{
		const TSharedPtr<FJsonObject>* Item = nullptr;
		FString Filename, Hash;
		if (!Value.IsValid() || !Value->TryGetObject(Item) || !Item || !Item->IsValid() ||
			!(*Item)->TryGetStringField(TEXT("Filename"), Filename) || !Allowed.Contains(Filename) || Result.Contains(Filename) ||
			!(*Item)->TryGetStringField(TEXT("Hash"), Hash) || Hash.IsEmpty())
		{
			OutError = TEXT("The build checkpoint contains an invalid file state.");
			return false;
		}
		Result.Add(Filename, Hash);
	}
	OutExpected = MoveTemp(Result);
	return true;
}

bool FAssetBuildFileBackup::SnapshotCurrent(TMap<FString, FString>& OutCurrent, FString& OutError) const
{
	OutCurrent.Reset();
	OutError.Reset();
	if (!IsInGameThread() || JournalFilename.IsEmpty() || Entries.IsEmpty())
	{
		OutError = TEXT("A prepared file backup is required on the game thread.");
		return false;
	}
	TMap<FString, FString> Current;
	for (const FEntry& Entry : Entries)
	{
		const FString Hash = IFileManager::Get().FileExists(*Entry.Filename) ? FVoxelAssetBaker::FileHash(Entry.Filename) : TEXT("Absent");
		if (Hash.IsEmpty())
		{
			OutError = TEXT("Cannot determine the current build file state: ") + Entry.Filename;
			return false;
		}
		Current.Add(Entry.Filename, Hash);
	}
	OutCurrent = MoveTemp(Current);
	return true;
}

bool FAssetBuildFileBackup::Restore(const TMap<FString, FString>& ExpectedCurrent, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || JournalFilename.IsEmpty() || Entries.IsEmpty() || bFinalized)
	{
		OutError = TEXT("A prepared file backup is required on the game thread.");
		return false;
	}
	FString JournalText;
	FString State;
	TSharedPtr<FJsonObject> Journal;
	if (!FFileHelper::LoadFileToString(JournalText, *JournalFilename) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(JournalText), Journal) || !Journal.IsValid() ||
		!Journal->TryGetStringField(TEXT("State"), State) || State != TEXT("Prepared"))
	{
		OutError = TEXT("The build backup journal is no longer prepared; files were not restored.");
		return false;
	}
	TMap<FString, const FEntry*> ByFilename;
	for (const FEntry& Entry : Entries) ByFilename.Add(Entry.Filename, &Entry);
	TSet<FString> Touched;
	for (const TPair<FString, FString>& Item : ExpectedCurrent)
	{
		const FEntry* const* Found = ByFilename.Find(Item.Key);
		if (!Found || Item.Value.IsEmpty())
		{
			OutError = TEXT("A requested restoration file is not in the prepared backup or lacks an expected state: ") + Item.Key;
			return false;
		}
		Touched.Add(Item.Key);
		const FEntry& Entry = **Found;
		const bool bExists = IFileManager::Get().FileExists(*Entry.Filename);
		const FString Actual = bExists ? FVoxelAssetBaker::FileHash(Entry.Filename) : TEXT("Absent");
		if (Actual.IsEmpty() || Actual != Item.Value || (Entry.bExisted && FVoxelAssetBaker::FileHash(Entry.BackupFilename) != Entry.Hash))
		{
			OutError = TEXT("A destination or its backup changed; restoration was not started: ") + Entry.Filename;
			return false;
		}
	}
	for (const TPair<FString, FString>& Item : ExpectedCurrent)
	{
		const FEntry& Entry = **ByFilename.Find(Item.Key);
		const bool bExists = IFileManager::Get().FileExists(*Entry.Filename);
		const FString Actual = bExists ? FVoxelAssetBaker::FileHash(Entry.Filename) : TEXT("Absent");
		if (Actual != Item.Value)
		{
			OutError = TEXT("A destination changed during restoration; inspect the journal: ") + Entry.Filename;
			return false;
		}
		if (Entry.bExisted)
		{
			TArray64<uint8> Bytes;
			if (!FFileHelper::LoadFileToArray(Bytes, *Entry.BackupFilename) || FVoxelAssetBaker::FileHash(Entry.BackupFilename) != Entry.Hash ||
				!FVoxelEditorAssetIO::SaveBytesAtomically(Bytes, Entry.Filename, OutError) || FVoxelAssetBaker::FileHash(Entry.Filename) != Entry.Hash)
			{
				OutError = TEXT("A build file could not be restored; inspect the journal: ") + Entry.Filename + TEXT(" ") + OutError;
				return false;
			}
		}
		else if (bExists && !IFileManager::Get().Delete(*Entry.Filename, true, false, true))
		{
			OutError = TEXT("A newly created build file could not be removed; inspect the journal: ") + Entry.Filename;
			return false;
		}
		if (!Checkpoint(Touched, OutError))
		{
			OutError = TEXT("A restored file could not be checkpointed; inspect the journal: ") + Entry.Filename + TEXT(" ") + OutError;
			return false;
		}
	}
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetBuildFileBackupReopenTest, "WHFramework.VoxelAsset.Build.FileBackupReopen", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetBuildFileBackupReopenTest::RunTest(const FString& Parameters)
{
	const FGuid Id = FGuid::NewGuid();
	const FString Name = TEXT("BackupTest_") + Id.ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/") + Name));
	TStrongObjectPtr<UVoxelAsset> Owner(NewObject<UVoxelAsset>(Package, *Name, RF_Public | RF_Standalone));
	Owner->Data.Id = Id;
	FVoxelAssetBuild Previous;
	FVoxelAssetBuild Staged;
	Staged.SourceId = Id;
	Staged.Id = FGuid::NewGuid();
	Staged.bSaved = true;
	FString Error;
	TestTrue(TEXT("A new source has no pending build journal"), FAssetBuildFileBackup::CheckNoPending(*Owner, Error));
	FVoxelAssetBuild Invalid = Staged;
	Invalid.SourceFiles.Add(Owner->GetManagedRoot() / Id.ToString(EGuidFormats::Digits) / TEXT("NotAGuid.png"));
	FAssetBuildFileBackup InvalidBackup;
	TestFalse(TEXT("Recovery cannot include a non-GUID managed file"), InvalidBackup.Capture(*Owner, Previous, Invalid, Error));
	FAssetBuildFileBackup Backup;
	if (!TestTrue(TEXT("A backup can be captured"), Backup.Capture(*Owner, Previous, Staged, Error)))
	{
		AddError(Error);
		return false;
	}
	TestFalse(TEXT("An unfinished journal blocks another build"), FAssetBuildFileBackup::CheckNoPending(*Owner, Error));
	FAssetBuildFileBackup Reopened;
	TestTrue(TEXT("The prepared journal can be reopened"), Reopened.Open(*Owner, Previous, Staged, Error));
	FVoxelAssetBuild RecoveredPrevious;
	FVoxelAssetBuild RecoveredStaged;
	FAssetBuildFileBackup Restarted;
	if (TestTrue(TEXT("The journal can recover its manifests after restart"), Restarted.Open(*Owner, Staged.Id, RecoveredPrevious, RecoveredStaged, Error)))
	{
		TestEqual(TEXT("The recovered build identity matches"), RecoveredStaged.Id, Staged.Id);
		TestEqual(TEXT("The recovered source identity matches"), RecoveredStaged.SourceId, Id);
		TestFalse(TEXT("The empty previous build stays empty"), RecoveredPrevious.Id.IsValid());
	}
	TMap<FString, FString> Current;
	if (TestTrue(TEXT("Current file states can be captured"), Reopened.SnapshotCurrent(Current, Error)))
	{
		TestTrue(TEXT("The source package has recorded sidecars"), Current.Num() > 0);
		TSet<FString> Touched;
		for (const TPair<FString, FString>& Pair : Current) { Touched.Add(Pair.Key); break; }
		TestTrue(TEXT("A touched file can be checkpointed"), Backup.Checkpoint(Touched, Error));
		TMap<FString, FString> Expected;
		if (TestTrue(TEXT("A reopened backup can read the checkpoint"), Reopened.ReadCheckpoint(Expected, Error)))
		{
			TestEqual(TEXT("Only the touched file is recorded"), Expected.Num(), 1);
			for (const FString& Filename : Touched) TestTrue(TEXT("The recorded state matches"), Expected.FindRef(Filename) == Current.FindRef(Filename));
		}
		Touched.Add(TEXT("unowned-file"));
		TestFalse(TEXT("A checkpoint cannot include an unowned file"), Backup.Checkpoint(Touched, Error));
		TMap<FString, FString> Changed = Current;
		for (TPair<FString, FString>& Pair : Changed)
		{
			Pair.Value = TEXT("not-the-current-hash");
			break;
		}
		TestFalse(TEXT("A changed destination is not restored"), Reopened.Restore(Changed, Error));
		TestTrue(TEXT("Unchanged captured states can be restored"), Reopened.Restore(Current, Error));
	}
	FString Json;
	const FString JournalFilename = Backup.GetJournalFilename();
	if (TestTrue(TEXT("The journal can be read"), FFileHelper::LoadFileToString(Json, *JournalFilename)))
	{
		const FString OriginalJson = Json;
		Json.ReplaceInline(*Owner->GetPathName(), TEXT("/Game/Unrelated.Unrelated"));
		if (TestTrue(TEXT("The modified journal can be written"), FFileHelper::SaveStringToFile(Json, *JournalFilename)))
		{
			FAssetBuildFileBackup Tampered;
			TestFalse(TEXT("A journal for a different source is rejected"), Tampered.Open(*Owner, Previous, Staged, Error));
		}
		if (TestTrue(TEXT("The journal can be restored for finalization"), FFileHelper::SaveStringToFile(OriginalJson, *JournalFilename)))
		{
			TestTrue(TEXT("The journal can be marked committed"), Backup.MarkCommitted(Error));
			TestTrue(TEXT("A committed journal no longer blocks building"), FAssetBuildFileBackup::CheckNoPending(*Owner, Error));
			FAssetBuildFileBackup Finished;
			TestFalse(TEXT("A committed journal cannot be reopened as prepared"), Finished.Open(*Owner, Previous, Staged, Error));
			TestFalse(TEXT("A previously opened handle cannot restore a committed journal"), Reopened.Restore(Current, Error));
		}
	}
	IFileManager::Get().Delete(*JournalFilename);
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(JournalFilename), false, false);
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FAssetBuildFileBackupRecoveryTest, "WHFramework.VoxelAsset.Build.FileBackupRecovery", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FAssetBuildFileBackupRecoveryTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	FString SourcePath;
	if (FParse::Value(FCommandLine::Get(), TEXT("VoxelBuildRecoverySource="), SourcePath))
	{
		OutBeautifiedNames.Add(TEXT("Source"));
		OutTestCommands.Add(SourcePath);
	}
}

bool FAssetBuildFileBackupRecoveryTest::RunTest(const FString& Parameters)
{
	UVoxelAsset* Template = LoadObject<UVoxelAsset>(nullptr, *Parameters);
	if (!TestNotNull(TEXT("The recovery fixture source is available"), Template)) return false;
	const FString Name = TEXT("VA_Recovery_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test") / Name));
	TStrongObjectPtr<UVoxelAsset> Source(DuplicateObject<UVoxelAsset>(Template, Package, *Name));
	if (!TestTrue(TEXT("The recovery fixture can be duplicated"), Source.IsValid())) return false;
	Source->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
	FAssetRegistryModule::AssetCreated(Source.Get());
	FString Error;
	if (!FVoxelEditorAssetIO::Save(Source.Get(), Error)) { AddError(TEXT("Save recovery fixture: ") + Error); return false; }
	FString Filename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(Package->GetName(), Filename, FPackageName::GetAssetPackageExtension())) return false;
	Filename = FPaths::ConvertRelativePathToFull(Filename);
	TArray<uint8> Original;
	if (!FFileHelper::LoadFileToArray(Original, *Filename)) { AddError(TEXT("Read recovery fixture package failed.")); return false; }
	const FString OriginalHash = FVoxelAssetBaker::FileHash(Filename);
	bool bRestored = false;
	ON_SCOPE_EXIT
	{
		// The fixture is unique to this test. Keep it readable even if a test
		// assertion aborts before the journal-driven restore is reached.
		if (!bRestored) FFileHelper::SaveArrayToFile(Original, *Filename);
	};
	FVoxelAssetBuild Previous;
	FVoxelAssetBuild Staged;
	Staged.SourceId = Source->Data.Id;
	Staged.Id = FGuid::NewGuid();
	Staged.bSaved = true;
	FAssetBuildFileBackup Backup;
	TSet<FString> Touched = {Filename};
	if (!Backup.Capture(*Source, Previous, Staged, Error) || !Backup.Checkpoint(Touched, Error))
	{
		AddError(TEXT("Prepare recovery: ") + Error);
		return false;
	}
	TArray<uint8> Changed = Original;
	Changed.Add(0x5a);
	if (!FFileHelper::SaveArrayToFile(Changed, *Filename) || !Backup.Checkpoint(Touched, Error))
	{
		AddError(TEXT("Write recovery checkpoint: ") + Error);
		return false;
	}
	FAssetBuildFileBackup Reopened;
	FVoxelAssetBuild RecoveredPrevious, RecoveredStaged;
	TMap<FString, FString> Expected;
	if (!Reopened.Open(*Source, Staged.Id, RecoveredPrevious, RecoveredStaged, Error) ||
		!Reopened.ReadCheckpoint(Expected, Error) || !Reopened.Restore(Expected, Error) || !Reopened.MarkRolledBack(Error))
	{
		AddError(TEXT("Recover saved fixture: ") + Error);
		return false;
	}
	bRestored = FVoxelAssetBaker::FileHash(Filename) == OriginalHash;
	TestTrue(TEXT("The original source package bytes were restored"), bRestored);
	TestTrue(TEXT("A completed recovery no longer blocks builds"), FAssetBuildFileBackup::CheckNoPending(*Source, Error));
	AddInfo(TEXT("Recovery fixture: ") + Source->GetPathName());
	return bRestored;
}
#endif
