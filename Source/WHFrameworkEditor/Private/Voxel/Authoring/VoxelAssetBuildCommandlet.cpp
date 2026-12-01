#include "Voxel/Authoring/VoxelAssetBuildCommandlet.h"

#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "JsonObjectConverter.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/VoxelEditorAssetIO.h"
#include "VoxelAssetBuildCommit.h"
#include "VoxelAssetBuildFileBackup.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxelAssetBuild, Log, All);

UVoxelAssetBuildCommandlet::UVoxelAssetBuildCommandlet()
{
	// Icon baking needs a real scene; Unreal allocates a null scene for non-client commandlets.
	IsClient = true;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

bool UVoxelAssetBuildCommandlet::WriteReport(const FString& InFilename, const TSharedRef<FJsonObject>& InReport, FString& OutError) const
{
	FString Json;
	if (!FJsonSerializer::Serialize(InReport, TJsonWriterFactory<>::Create(&Json)) || !IFileManager::Get().MakeDirectory(*FPaths::GetPath(InFilename), true))
	{
		OutError = TEXT("Cannot serialize the batch report or create its directory.");
		return false;
	}
	if (!FVoxelEditorAssetIO::SaveTextAtomically(Json, InFilename, OutError))
	{
		OutError = TEXT("Cannot commit the batch report: ") + OutError;
		return false;
	}
	return true;
}

bool UVoxelAssetBuildCommandlet::BuildOne(const TSharedRef<FJsonObject>& InOutEntry)
{
	InOutEntry->SetBoolField(TEXT("bSaved"), false);
	InOutEntry->SetBoolField(TEXT("ProductsSaved"), false);
	InOutEntry->SetBoolField(TEXT("SourceSaved"), false);
	const FString SourcePath = InOutEntry->GetStringField(TEXT("Source"));
	FGuid BuildId;
	FGuid::Parse(InOutEntry->GetStringField(TEXT("BuildId")), BuildId);
	TStrongObjectPtr<UVoxelAsset> Source(Cast<UVoxelAsset>(FSoftObjectPath(SourcePath).TryLoad()));
	if (!Source.IsValid() || Source->GetOutermost()->IsDirty())
	{
		InOutEntry->SetStringField(TEXT("Status"), TEXT("SourceRejected"));
		InOutEntry->SetStringField(TEXT("Error"), TEXT("Source is missing, is not UVoxelAsset, or already has unsaved changes."));
		return false;
	}
	FString PathError;
	if (!FVoxelAssetEditing::ValidateManagedPaths(*Source, PathError) || !FVoxelAssetEditing::ValidateUniqueIdentity(*Source, PathError) ||
		!FVoxelAssetBuildFileBackup::CheckNoPending(*Source, PathError))
	{
		InOutEntry->SetStringField(TEXT("Status"), TEXT("SourceRejected"));
		InOutEntry->SetStringField(TEXT("Error"), PathError);
		return false;
	}
	const FVoxelAssetData Snapshot = Source->Data;
	const EVoxelAssetRenderMode RenderMode = Source->GetRenderMode();
	const FVoxelAssetThumbnailFraming IconFraming = Source->ThumbnailFraming;

	const FString Hash = FVoxelAssetBaker::SourceFingerprint(Snapshot, RenderMode, IconFraming);
	const FGuid Revision = Source->Revision;
	InOutEntry->SetStringField(TEXT("SourceHash"), Hash);
	FVoxelAssetBuild Result;
	FString Error;
	const bool bBuilt = FVoxelAssetBaker::Build(Snapshot, Hash, BuildId, [] { return IsEngineExitRequested(); }, Result, Error, RenderMode, IconFraming);
	TSharedRef<FJsonObject> BuildObject = MakeShared<FJsonObject>();
	FJsonObjectConverter::UStructToJsonObject(FVoxelAssetBuild::StaticStruct(), &Result, BuildObject, 0, 0);
	InOutEntry->SetObjectField(TEXT("Build"), BuildObject);
	InOutEntry->SetBoolField(TEXT("ProductsSaved"), bBuilt && Result.bSaved);
	if (!bBuilt || !Result.bSaved)
	{
		InOutEntry->SetStringField(TEXT("Status"), IsEngineExitRequested() ? TEXT("Cancelled") : TEXT("BuildFailed"));
		InOutEntry->SetStringField(TEXT("Error"), Error);
		return false;
	}
	if (Source->Revision != Revision || FVoxelAssetBaker::SourceFingerprint(*Source) != Hash)
	{
		InOutEntry->SetStringField(TEXT("Status"), TEXT("SourceChanged"));
		InOutEntry->SetStringField(TEXT("Error"), TEXT("Products were saved but the source changed; its manifest was not replaced."));
		return false;
	}
	// A successful bake alone does not prove that its saved packages and sidecars
	// still match the manifest. Never replace the source's previous build with
	// a result that the editor publisher would reject.
	if (!FVoxelAssetBaker::ValidateProducts(Result, Error, Source.Get()))
	{
		InOutEntry->SetStringField(TEXT("Status"), TEXT("ProductValidationFailed"));
		InOutEntry->SetStringField(TEXT("Error"), Error);
		return false;
	}
	FVoxelAssetBuild Committed;
	if (!FVoxelAssetBuildCommit::Execute(*Source, Result, [] { return IsEngineExitRequested(); }, Committed, Error))
	{
		InOutEntry->SetStringField(TEXT("Status"), TEXT("CommitFailed"));
		InOutEntry->SetStringField(TEXT("Error"), Error);
		return false;
	}
	BuildObject = MakeShared<FJsonObject>();
	FJsonObjectConverter::UStructToJsonObject(FVoxelAssetBuild::StaticStruct(), &Committed, BuildObject, 0, 0);
	InOutEntry->SetObjectField(TEXT("Build"), BuildObject);
	FString CleanupWarning;
	if (!FVoxelAssetBuildCommit::CleanupStaged(*Source, Result, Committed, CleanupWarning))
	{
		InOutEntry->SetStringField(TEXT("CleanupWarning"), CleanupWarning);
	}
	if (!FVoxelAssetBuildCommit::CleanupRetired(*Source, CleanupWarning))
	{
		InOutEntry->SetStringField(TEXT("RetiredCleanupWarning"), CleanupWarning);
	}
	BuildObject = MakeShared<FJsonObject>();
	FJsonObjectConverter::UStructToJsonObject(FVoxelAssetBuild::StaticStruct(), &Source->LastBuild, BuildObject, 0, 0);
	InOutEntry->SetObjectField(TEXT("Build"), BuildObject);
	InOutEntry->SetBoolField(TEXT("bSaved"), true);
	InOutEntry->SetBoolField(TEXT("SourceSaved"), true);
	InOutEntry->SetStringField(TEXT("Status"), TEXT("Saved"));
	InOutEntry->SetStringField(TEXT("Error"), FString());
	return true;
}

int32 UVoxelAssetBuildCommandlet::Main(const FString& InParameters)
{
	FString RecoverySourcePath;
	if (FParse::Value(*InParameters, TEXT("RecoverSource="), RecoverySourcePath))
	{
		FString RecoveryBuildText;
		FGuid RecoveryBuildId;
		if (!FParse::Value(*InParameters, TEXT("RecoverBuild="), RecoveryBuildText) || !FGuid::Parse(RecoveryBuildText, RecoveryBuildId) || !RecoveryBuildId.IsValid())
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("Recovery requires -RecoverSource=<object path> and -RecoverBuild=<build GUID>."));
			return 2;
		}
		TStrongObjectPtr<UVoxelAsset> RecoverySource;
		FString RecoverySourceIdText;
		if (FParse::Value(*InParameters, TEXT("RecoverSourceId="), RecoverySourceIdText))
		{
			FGuid RecoverySourceId;
			const FSoftObjectPath SourceObjectPath(RecoverySourcePath);
			const FString PackageName = SourceObjectPath.GetLongPackageName();
			const FString ObjectName = SourceObjectPath.GetAssetName();
			if (!FGuid::Parse(RecoverySourceIdText, RecoverySourceId) || !RecoverySourceId.IsValid() ||
				!FPackageName::IsValidObjectPath(RecoverySourcePath) || !SourceObjectPath.GetSubPathString().IsEmpty() ||
				ObjectName != FPackageName::GetLongPackageAssetName(PackageName))
			{
				UE_LOG(LogVoxelAssetBuild, Error, TEXT("Recovery source identity or object path is invalid."));
				return 2;
			}
			// A damaged source package may not load. A transient identity object
			// lets the journal validate its mount, object path and GUID without
			// reading or saving that damaged package in this commandlet process.
			UPackage* Package = CreatePackage(*PackageName);
			if (!Package || Package->IsDirty() || StaticFindObjectFast(UObject::StaticClass(), Package, FName(*ObjectName)))
			{
				UE_LOG(LogVoxelAssetBuild, Error, TEXT("Recovery source package is already loaded or dirty; no files were changed."));
				return 2;
			}
			RecoverySource.Reset(NewObject<UVoxelAsset>(Package, *ObjectName, RF_Transient));
			if (!RecoverySource.IsValid())
			{
				UE_LOG(LogVoxelAssetBuild, Error, TEXT("Cannot create the recovery identity; no files were changed."));
				return 2;
			}
			RecoverySource->Data.Id = RecoverySourceId;
		}
		else
		{
			RecoverySource.Reset(Cast<UVoxelAsset>(FSoftObjectPath(RecoverySourcePath).TryLoad()));
		}
		if (!RecoverySource.IsValid() || RecoverySource->GetOutermost()->IsDirty())
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("Recovery source is unavailable or dirty; no files were changed."));
			return 2;
		}
		FVoxelAssetBuild Previous, Staged;
		FVoxelAssetBuildFileBackup Recovery;
		TMap<FString, FString> Expected;
		FString RecoveryError;
		if (!Recovery.Open(*RecoverySource, RecoveryBuildId, Previous, Staged, RecoveryError) ||
			!Recovery.ReadCheckpoint(Expected, RecoveryError) || !Recovery.Restore(Expected, RecoveryError) ||
			!Recovery.MarkRolledBack(RecoveryError))
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("Build recovery did not complete: %s"), *RecoveryError);
			return 1;
		}
		UE_LOG(LogVoxelAssetBuild, Display, TEXT("Build recovery completed for %s; the restored packages must be loaded in a new editor session."), *RecoverySourcePath);
		return 0;
	}
	FString JobsFilename;
	if (!FParse::Value(*InParameters, TEXT("Jobs="), JobsFilename))
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("Supply -Jobs=<json> containing Version=1 and an ordered Jobs array of Source object paths and optional BuildId values."));
		return 2;
	}
	JobsFilename = FPaths::ConvertRelativePathToFull(JobsFilename);
	const int64 FileSize = IFileManager::Get().FileSize(*JobsFilename);
	if (FileSize < 1 || FileSize > 1024 * 1024)
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("Job file is missing, empty, or larger than 1 MiB."));
		return 2;
	}
	FString Json;
	TSharedPtr<FJsonObject> Input;
	if (!FFileHelper::LoadFileToString(Json, *JobsFilename) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Input) || !Input.IsValid())
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("Cannot parse the batch job JSON."));
		return 2;
	}
	double Version = 0.0;
	const TArray<TSharedPtr<FJsonValue>>* Jobs = nullptr;
	if (!Input->TryGetNumberField(TEXT("Version"), Version) || Version != 1.0 || !Input->TryGetArrayField(TEXT("Jobs"), Jobs) || Jobs->IsEmpty() || Jobs->Num() > 256)
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("Batch format requires Version=1 and between one and 256 Jobs."));
		return 2;
	}
	TArray<TSharedPtr<FJsonValue>> Entries;
	TSet<FString> SourcePaths;
	TSet<FGuid> BuildIds;
	for (const TSharedPtr<FJsonValue>& Value : *Jobs)
	{
		if (!Value.IsValid() || Value->Type != EJson::Object)
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("Every job must be an object."));
			return 2;
		}
		const TSharedPtr<FJsonObject> Job = Value->AsObject();
		FString SourcePath;
		FString Identity;
		FGuid BuildId;
		if (!Job->TryGetStringField(TEXT("Source"), SourcePath) || !FPackageName::IsValidObjectPath(SourcePath) || SourcePaths.Contains(SourcePath))
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("Source object paths must be valid and unique; wildcards and package searches are not supported."));
			return 2;
		}
		if (Job->TryGetStringField(TEXT("BuildId"), Identity))
		{
			if (!FGuid::Parse(Identity, BuildId) || !BuildId.IsValid())
			{
				UE_LOG(LogVoxelAssetBuild, Error, TEXT("A supplied BuildId is invalid."));
				return 2;
			}
		}
		else
		{
			BuildId = FGuid::NewGuid();
		}
		if (BuildIds.Contains(BuildId))
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("Each source requires a distinct build identity."));
			return 2;
		}
		SourcePaths.Add(SourcePath);
		BuildIds.Add(BuildId);
		TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("Source"), SourcePath);
		Entry->SetStringField(TEXT("BuildId"), BuildId.ToString(EGuidFormats::DigitsWithHyphens));
		Entry->SetStringField(TEXT("Status"), TEXT("Pending"));
		Entry->SetBoolField(TEXT("bSaved"), false);
		Entries.Add(MakeShared<FJsonValueObject>(Entry));
	}
	const FGuid BatchId = FGuid::NewGuid();
	FString ReportFilename;
	if (!FParse::Value(*InParameters, TEXT("Report="), ReportFilename))
	{
		ReportFilename = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelAsset") / (TEXT("Batch_") + BatchId.ToString(EGuidFormats::Digits) + TEXT(".json"));
	}
	ReportFilename = FPaths::ConvertRelativePathToFull(ReportFilename);
	if (FPaths::IsSamePath(JobsFilename, ReportFilename))
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("Report and input job file must differ."));
		return 2;
	}
	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	Report->SetNumberField(TEXT("Version"), 1);
	Report->SetStringField(TEXT("BatchId"), BatchId.ToString(EGuidFormats::DigitsWithHyphens));
	Report->SetStringField(TEXT("StartedAt"), FDateTime::UtcNow().ToIso8601());
	Report->SetArrayField(TEXT("Jobs"), Entries);
	FString Error;
	if (!WriteReport(ReportFilename, Report, Error))
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("%s"), *Error);
		return 2;
	}
	int32 Failed = 0;
	for (const TSharedPtr<FJsonValue>& Value : Entries)
	{
		const TSharedRef<FJsonObject> Entry = Value->AsObject().ToSharedRef();
		if (IsEngineExitRequested())
		{
			Entry->SetStringField(TEXT("Status"), TEXT("Cancelled"));
			++Failed;
			continue;
		}
		Entry->SetStringField(TEXT("Status"), TEXT("Building"));
		if (!WriteReport(ReportFilename, Report, Error))
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("%s"), *Error);
			return 2;
		}
		if (!BuildOne(Entry))
		{
			++Failed;
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("%s: %s"), *Entry->GetStringField(TEXT("Source")), *Entry->GetStringField(TEXT("Error")));
		}
		else
		{
			UE_LOG(LogVoxelAssetBuild, Display, TEXT("Saved %s"), *Entry->GetStringField(TEXT("Source")));
		}
		if (!WriteReport(ReportFilename, Report, Error))
		{
			UE_LOG(LogVoxelAssetBuild, Error, TEXT("%s"), *Error);
			return 2;
		}
	}
	Report->SetNumberField(TEXT("Failed"), Failed);
	Report->SetNumberField(TEXT("Succeeded"), Entries.Num() - Failed);
	Report->SetStringField(TEXT("CompletedAt"), FDateTime::UtcNow().ToIso8601());
	if (!WriteReport(ReportFilename, Report, Error))
	{
		UE_LOG(LogVoxelAssetBuild, Error, TEXT("%s"), *Error);
		return 2;
	}
	UE_LOG(LogVoxelAssetBuild, Display, TEXT("Batch report: %s"), *ReportFilename);
	return Failed == 0 ? 0 : 1;
}

