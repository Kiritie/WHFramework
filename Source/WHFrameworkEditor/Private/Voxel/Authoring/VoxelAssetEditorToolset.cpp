#include "Voxel/Authoring/VoxelAssetEditorToolset.h"

#include "AssetToolsModule.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/AssetManager.h"
#include "IAssetTools.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "JsonObjectConverter.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetAIContract.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetFactory.h"
#include "Voxel/Authoring/VoxelAssetGeometryTools.h"
#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "UObject/MetaData.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Prefabs/Data/VoxelPrefabData.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Voxels/Data/VoxelData.h"

namespace VoxelAssetEditorToolsetPrivate
{
	bool CanImportPolygonData(UVoxelAsset& InAsset, FString& OutError)
	{
		if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
		{
			OutError = TEXT("Import polygon data with PIE and simulation stopped.");
			return false;
		}
		if (UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(&InAsset))
			{
				if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor") && !static_cast<FVoxelAssetToolkit*>(Instance)->CanModify())
				{
					OutError = TEXT("Finish the active voxel editor operation before importing.");
					return false;
				}
			}
		}
		return true;
	}
}

FString UVoxelAssetEditorToolset::MigrateIKIdentities(const FString& SourcePath, const FString& ExpectedRevision)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	FString Error;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Revision != Source->Revision ||
		!VoxelAssetEditorToolsetPrivate::CanImportPolygonData(*Source, Error))
	{
		return TEXT("Error: the source or revision is invalid, or editing is unavailable: ") + Error;
	}
	FVoxelAssetData Candidate = Source->Data;
	int32 Migrated = 0;
	for (FVoxelAssetIKChain& Chain : Candidate.RuntimeIKChains)
	{
		if (!Chain.Id.IsValid())
		{
			Chain.Id = FGuid::NewGuid();
			++Migrated;
		}
	}
	if (Migrated == 0) return TEXT("No IK identities require migration.");
	if (!FVoxelAssetEditing::Commit(*Source, Revision, Candidate, FText::FromString(TEXT("Migrate IK identities")), Error))
	{
		return TEXT("Error: IK identity migration failed: ") + Error;
	}
	return FString::Printf(TEXT("Migrated %d IK identities; save the source."), Migrated);
}

FString UVoxelAssetEditorToolset::AdoptRestoredBuildProduct(const FString& SourcePath, const FString& ExpectedRevision, const FString& ExpectedBuild, const FString& ProductPath, const FString& BackupBuild)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	FGuid Build;
	FGuid BackupId;
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor || !Source || Source->GetOutermost()->IsDirty() ||
		!FGuid::Parse(ExpectedRevision, Revision) || Revision != Source->Revision ||
		!FGuid::Parse(ExpectedBuild, Build) || Build != Source->LastBuild.Id || !FGuid::Parse(BackupBuild, BackupId))
	{
		return TEXT("Error: a saved source, current revision, build and backup identity are required outside PIE.");
	}
	FVoxelAssetBuild Candidate = Source->LastBuild;
	FVoxelAssetProduct* Product = Candidate.Products.FindByPredicate([&ProductPath](const FVoxelAssetProduct& Entry)
	{
		return Entry.Asset.ToString() == ProductPath && !Entry.PackageHash.IsEmpty();
	});
	if (!Product) return TEXT("Error: the product is not owned by the current build.");
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Voxels") / Source->Data.Id.ToString(EGuidFormats::Digits) / TEXT("Transactions") / BackupId.ToString(EGuidFormats::Digits);
	FString Json;
	TSharedPtr<FJsonObject> Journal;
	FString JournalSource;
	FString JournalBuild;
	FString JournalObject;
	FString State;
	const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
	if (!FFileHelper::LoadFileToString(Json, *(Directory / TEXT("Journal.json"))) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Journal) || !Journal ||
		!Journal->TryGetStringField(TEXT("SourceId"), JournalSource) || JournalSource != Source->Data.Id.ToString(EGuidFormats::Digits) ||
		!Journal->TryGetStringField(TEXT("BuildId"), JournalBuild) || JournalBuild != BackupId.ToString(EGuidFormats::Digits) ||
		!Journal->TryGetStringField(TEXT("SourceObject"), JournalObject) || JournalObject != Source->GetPathName() ||
		!Journal->TryGetStringField(TEXT("State"), State) || State != TEXT("Committed") || !Journal->TryGetArrayField(TEXT("Files"), Files))
	{
		return TEXT("Error: the committed backup journal does not match this source.");
	}
	const FString Filename = FPaths::ConvertRelativePathToFull(FPackageName::LongPackageNameToFilename(Product->Asset.GetLongPackageName(), FPackageName::GetAssetPackageExtension()));
	for (const TCHAR* Extension : {TEXT("uasset"), TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
	{
		const FString Path = FPaths::ChangeExtension(Filename, Extension);
		const TSharedPtr<FJsonValue>* Entry = Files->FindByPredicate([&Path](const TSharedPtr<FJsonValue>& Value)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FString Recorded;
			return Value.IsValid() && Value->TryGetObject(Object) && Object && Object->IsValid() &&
				(*Object)->TryGetStringField(TEXT("Filename"), Recorded) && FPaths::IsSamePath(Recorded, Path);
		});
		const TSharedPtr<FJsonObject> Item = Entry ? (*Entry)->AsObject() : nullptr;
		bool bExisted = false;
		FString Hash;
		FString Backup;
		if (!Item || !Item->TryGetBoolField(TEXT("Existed"), bExisted) || !Item->TryGetStringField(TEXT("Hash"), Hash) ||
			!Item->TryGetStringField(TEXT("Backup"), Backup) || bExisted != IFileManager::Get().FileExists(*Path) ||
			(bExisted && (Backup.Contains(TEXT("/")) || Backup.Contains(TEXT("\\")) || Hash.IsEmpty() ||
				FVoxelAssetBaker::FileHash(Directory / Backup) != Hash || FVoxelAssetBaker::FileHash(Path) != Hash)))
		{
			return TEXT("Error: the restored product does not match every file in the backup journal: ") + Path;
		}
	}
	Product->PackageHash = FVoxelAssetBaker::PackageHash(Product->Asset.GetLongPackageName());
	FString Error;
	// bSaved 记录产物已安全保存；源是否过期由源指纹另行判断。
	Candidate.bSaved = true;
	if (Product->PackageHash.IsEmpty() || !FVoxelAssetBaker::ValidateProducts(Candidate, Error, Source))
	{
		return TEXT("Error: the recovered build does not validate: ") + Error;
	}
	const FScopedTransaction Transaction(FText::FromString(TEXT("Adopt restored voxel build product")));
	Source->Modify();
	Source->LastBuild = MoveTemp(Candidate);
	Source->Revision = FGuid::NewGuid();
	Source->MarkPackageDirty();
	Source->PostEditChange();
	return TEXT("Restored build product adopted; save the source before rebuilding.");
}

FString UVoxelAssetEditorToolset::EditPrefabCells(const FString& AssetPath, const FString& EditsJson)
{
	UVoxelPrefabData* Prefab = LoadObject<UVoxelPrefabData>(nullptr, *AssetPath);
	if (!Prefab) return TEXT("Error: cannot load voxel prefab: ") + AssetPath;
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
		return TEXT("Error: editing a prefab requires the editor with PIE stopped");
	TArray<TSharedPtr<FJsonValue>> Edits;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(EditsJson), Edits) || Edits.IsEmpty())
		return TEXT("Error: provide a nonempty JSON array of prefab cell edits");
	FVoxelPrefabSaveData Placement;
	FVoxelPrefabSaveData Candidate;
	FString Error;
	if (!Prefab->DecodePlacementCells(Placement, Error) || !Prefab->DecodeCells(Candidate, Error))
		return TEXT("Error: cannot decode prefab: ") + Error;
	FIntVector PlacementOffset;
	if (!Prefab->GetPlacementOffset(PlacementOffset, Error)) return TEXT("Error: invalid prefab offset: ") + Error;
	TMap<FIntVector, int32> Indices;
	for (int32 Index = 0; Index < Placement.Cells.Num(); ++Index)
	{
		if (Indices.Contains(Placement.Cells[Index].Offset)) return TEXT("Error: prefab contains duplicate cells");
		Indices.Add(Placement.Cells[Index].Offset, Index);
	}
	TSet<FIntVector> Edited;
	for (const TSharedPtr<FJsonValue>& Value : Edits)
	{
		const TSharedPtr<FJsonObject>* Edit;
		if (!Value.IsValid() || !Value->TryGetObject(Edit)) return TEXT("Error: each edit must be an object");
		int32 X, Y, Z, ExpectedState = 0, TargetState = 0;
		bool bExpectedClear = false, bTargetClear, bExpectedAbsent = false;
		FString ExpectedId, TargetId;
		if (!(*Edit)->TryGetNumberField(TEXT("x"), X) || !(*Edit)->TryGetNumberField(TEXT("y"), Y) ||
			!(*Edit)->TryGetNumberField(TEXT("z"), Z) ||
			!(*Edit)->TryGetBoolField(TEXT("clear"), bTargetClear))
			return TEXT("Error: edit requires x, y, z and clear");
		(*Edit)->TryGetBoolField(TEXT("expectedAbsent"), bExpectedAbsent);
		if (!bExpectedAbsent && (!(*Edit)->TryGetBoolField(TEXT("expectedClear"), bExpectedClear) ||
			!(*Edit)->TryGetStringField(TEXT("expectedId"), ExpectedId) || !(*Edit)->TryGetNumberField(TEXT("expectedState"), ExpectedState)))
			return TEXT("Error: existing cell edit requires expectedClear, expectedId and expectedState");
		if (!bTargetClear && (!(*Edit)->TryGetStringField(TEXT("id"), TargetId) || !(*Edit)->TryGetNumberField(TEXT("state"), TargetState)))
			return TEXT("Error: non-clear target requires id and state");
		const FIntVector Position(X, Y, Z);
		const int32* Index = Indices.Find(Position);
		if (Edited.Contains(Position)) return TEXT("Error: edited cell is repeated: ") + Position.ToString();
		Edited.Add(Position);
		if (bExpectedAbsent)
		{
			if (Index) return TEXT("Error: expected an absent cell: ") + Position.ToString();
			FIntVector Local;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				const int64 Coordinate = int64(Position[Axis]) - PlacementOffset[Axis];
				if (Coordinate < MIN_int32 || Coordinate > MAX_int32) return TEXT("Error: prefab local cell is out of bounds");
				Local[Axis] = int32(Coordinate);
			}
			FVoxelPrefabCell& Next = Candidate.Cells.AddDefaulted_GetRef();
			Next.Offset = Local;
			Next.bClear = bTargetClear;
			Next.Item = bTargetClear ? FVoxelItem() : FVoxelItem(FPrimaryAssetId::FromString(TargetId), TargetState, 1);
			continue;
		}
		if (!Index) return TEXT("Error: edited cell is missing: ") + Position.ToString();
		const FVoxelPrefabCell& Current = Placement.Cells[*Index];
		if (Current.bClear != bExpectedClear || Current.Item.VoxelAssetID.ToString() != ExpectedId || Current.Item.State != ExpectedState)
			return TEXT("Error: prefab cell differs from expected value: ") + Position.ToString();
		FVoxelPrefabCell& Next = Candidate.Cells[*Index];
		Next.bClear = bTargetClear;
		Next.Item = bTargetClear ? FVoxelItem() : FVoxelItem(FPrimaryAssetId::FromString(TargetId), TargetState, 1);
	}
	TArray<UVoxelData*> VoxelAssets;
	TSet<FPrimaryAssetId> ReferencedIds;
	TArray<FPrimaryAssetId> PendingIds;
	for (const FVoxelPrefabCell& Cell : Candidate.Cells)
	{
		if (!Cell.bClear && !ReferencedIds.Contains(Cell.Item.VoxelAssetID))
		{
			ReferencedIds.Add(Cell.Item.VoxelAssetID);
			PendingIds.Add(Cell.Item.VoxelAssetID);
		}
	}
	for (int32 Index = 0; Index < PendingIds.Num(); ++Index)
	{
		const FPrimaryAssetId Id = PendingIds[Index];
		const FSoftObjectPath Path = UAssetManager::Get().GetPrimaryAssetPath(Id);
		UVoxelData* Voxel = Path.IsValid() ? Cast<UVoxelData>(Path.TryLoad()) : nullptr;
		if (!Voxel || Voxel->GetPrimaryAssetId() != Id || !Voxel->bRegisterBlock)
			return TEXT("Error: prefab or drop references an unregistered voxel asset: ") + Id.ToString();
		VoxelAssets.Add(Voxel);
		const FPrimaryAssetId DropId = Voxel->DropAssetID;
		if (Voxel->DropCount > 0 && DropId.IsValid() && DropId.PrimaryAssetType == FPrimaryAssetType(TEXT("Voxel")) &&
			!ReferencedIds.Contains(DropId))
		{
			ReferencedIds.Add(DropId);
			PendingIds.Add(DropId);
		}
	}
	FVoxelRegistry Registry;
	if (!Registry.Build(VoxelAssets, false, Error))
		return TEXT("Error: cannot build voxel registry: ") + Error;
	if (!UVoxelPrefabData::ValidateCells(Candidate, *Registry.GetSnapshot(), Error))
		return TEXT("Error: edited prefab is invalid: ") + Error;
	UVoxelPrefabData* Prepared = DuplicateObject<UVoxelPrefabData>(Prefab, GetTransientPackage());
	if (!Prepared->SetPackedData(Candidate, Error)) return TEXT("Error: cannot pack edited prefab: ") + Error;
	const FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetEditorToolset", "EditPrefabCells", "Edit voxel prefab cells"));
	Prefab->Modify();
	Prefab->PackedPalette = MoveTemp(Prepared->PackedPalette);
	Prefab->PackedCells = MoveTemp(Prepared->PackedCells);
	Prefab->Data = MoveTemp(Prepared->Data);
	Prefab->MarkPackageDirty();
	Prefab->PostEditChange();
	return FString::Printf(TEXT("Updated %d prefab cells; save the asset explicitly."), Edited.Num());
}

TSharedPtr<SVoxelAssetViewport> UVoxelAssetEditorToolset::FindPreview(const FString& SourcePath)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!Source || !GEditor) return nullptr;
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(Source))
	{
		if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor"))
		{
			return static_cast<FVoxelAssetToolkit*>(Instance)->ViewportWidget;
		}
	}
	return nullptr;
}

FString UVoxelAssetEditorToolset::GetPreviewCamera(const FString& SourcePath)
{
	const TSharedPtr<SVoxelAssetViewport> Preview = FindPreview(SourcePath);
	return Preview ? Preview->GetCamera() : TEXT("Error: open the voxel asset editor first.");
}

FString UVoxelAssetEditorToolset::SetPreviewCamera(const FString& SourcePath, const FString& Projection, FVector Location, FRotator Rotation, float FieldOfView, float OrthoZoom)
{
	const TSharedPtr<SVoxelAssetViewport> Preview = FindPreview(SourcePath);
	if (!Preview) return TEXT("Error: open the voxel asset editor first.");
	FString Error;
	return Preview->SetCamera(Projection, Location, Rotation, FieldOfView, OrthoZoom, Error) ? Preview->GetCamera() : TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::CapturePreview(const FString& SourcePath, int32 Width, int32 Height)
{
	const TSharedPtr<SVoxelAssetViewport> Preview = FindPreview(SourcePath);
	if (!Preview) return TEXT("Error: open the voxel asset editor first.");
	FString Path;
	FString Error;
	return Preview->Capture(Width, Height, Path, Error) ? Path : TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::CapturePreviewSubject(const FString& SourcePath, int32 Scale, const FString& Angle, const FString& Background)
{
	const TSharedPtr<SVoxelAssetViewport> Preview = FindPreview(SourcePath);
	if (!Preview) return TEXT("Error: open the voxel asset editor first.");
	FString Path;
	FString Error;
	return Preview->CaptureSubject(Scale, Angle, Background, Path, Error) ? Path : TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::GetPreviewLighting(const FString& SourcePath)
{
	const TSharedPtr<SVoxelAssetViewport> Preview = FindPreview(SourcePath);
	return Preview ? Preview->GetLighting() : TEXT("Error: open the voxel asset editor first.");
}

FString UVoxelAssetEditorToolset::SetPreviewLighting(const FString& SourcePath, FRotator Direction, float LightIntensity, float SkyIntensity)
{
	const TSharedPtr<SVoxelAssetViewport> Preview = FindPreview(SourcePath);
	if (!Preview) return TEXT("Error: open the voxel asset editor first.");
	FString Error;
	return Preview->SetLighting(Direction, LightIntensity, SkyIntensity, Error) ? Preview->GetLighting() : TEXT("Error: ") + Error;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#endif

FString UVoxelAssetEditorToolset::CreateSource(const FString& FolderPath, const FString& AssetName, const FString& ClassPath, const FString& RenderMode)
{
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: create voxel sources with PIE and simulation stopped.");
	}
	const int64 Mode = StaticEnum<EVoxelAssetRenderMode>()->GetValueByNameString(RenderMode);
	if (Mode != static_cast<int64>(EVoxelAssetRenderMode::Pixel) && Mode != static_cast<int64>(EVoxelAssetRenderMode::LowPoly))
	{
		return TEXT("Error: choose Pixel or LowPoly when creating the source.");
	}
	const FString PackageName = FolderPath / AssetName;
	if (!AssetName.StartsWith(TEXT("VA_"), ESearchCase::CaseSensitive) || AssetName.Len() <= 3 ||
		!FPackageName::IsValidObjectPath(PackageName + TEXT(".") + AssetName) || !FPackageName::IsValidLongPackageName(PackageName))
	{
		return TEXT("Error: provide a valid content folder and an asset name beginning with VA_.");
	}
	UClass* AssetClass = ClassPath.IsEmpty() ? UVoxelAsset::StaticClass() : LoadObject<UClass>(nullptr, *ClassPath);
	if (!AssetClass || !AssetClass->IsChildOf(UVoxelAsset::StaticClass()) || AssetClass->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
	{
		return TEXT("Error: the requested class must be a concrete VoxelAsset class.");
	}
	if (FindPackage(nullptr, *PackageName) || FPackageName::DoesPackageExist(PackageName))
	{
		return TEXT("Error: an asset package already exists at the requested path.");
	}
	UVoxelAssetFactory* Factory = NewObject<UVoxelAssetFactory>();
	Factory->PickedClass = AssetClass;
	Factory->InitialRenderMode = static_cast<EVoxelAssetRenderMode>(Mode);
	UVoxelAsset* Asset = Cast<UVoxelAsset>(FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().CreateAsset(AssetName, FolderPath, AssetClass, Factory));
	if (!Asset) return TEXT("Error: the voxel source could not be created.");
	return TEXT("Created unsaved voxel source: ") + Asset->GetPathName();
}

FString UVoxelAssetEditorToolset::DescribeEdits(const FString& SourcePath)
{
	const UVoxelAsset* Source = SourcePath.IsEmpty() ? nullptr : LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!SourcePath.IsEmpty() && !Source)
	{
		return TEXT("Error: voxel source not found.");
	}
	const EVoxelAssetRenderMode Mode = Source ? Source->GetRenderMode() : EVoxelAssetRenderMode::Pixel;
	const UEnum* Types = StaticEnum<EVoxelAssetEdit>();
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Names;
	for (int32 Index = 0; Index < Types->NumEnums() - 1; ++Index)
	{
		const EVoxelAssetEdit Type = static_cast<EVoxelAssetEdit>(Types->GetValueByIndex(Index));
		if (Type != EVoxelAssetEdit::None && FVoxelAssetEditing::SupportsEdit(Mode, Type))
		{
			Names.Add(MakeShared<FJsonValueString>(Types->GetNameStringByIndex(Index)));
		}
	}
	Result->SetArrayField(TEXT("types"), Names);
	if (Mode == EVoxelAssetRenderMode::LowPoly)
	{
		Result->SetStringField(TEXT("usage"), TEXT("Use ImportPolygonAssembly for a manifest of separate part files or ImportPolygonSurface for one local vertex and triangle file up to 128 MiB. ApplyEdits accepts supported edit operations and the current revision."));
	}
	Result->SetObjectField(TEXT("fields"), FJsonObjectConverter::UStructToJsonObject(FVoxelAssetEdit()));
	TSharedPtr<FJsonObject> ModelSchema;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FVoxelAssetAIContract::BuildSchema()), ModelSchema) || !ModelSchema.IsValid())
	{
		return TEXT("Error: cannot describe the model response schema.");
	}
	if (Mode == EVoxelAssetRenderMode::Pixel)
	{
		Result->SetObjectField(TEXT("modelResponseSchema"), ModelSchema);
	}
	if (Mode == EVoxelAssetRenderMode::Pixel)
	{
		Result->SetStringField(TEXT("usage"), TEXT("Submit either a JSON array of operations or an object matching modelResponseSchema; all groups in an object are applied. Read the source revision immediately before editing; unspecified fields retain their default values. Locked data cannot be changed."));
	}
	FString Json;
	if (!FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json))) return TEXT("Error: cannot describe voxel edit operations.");
	return Json;
}

FString UVoxelAssetEditorToolset::GetSource(const FString& SourcePath)
{
	const UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!Source) return TEXT("Error: voxel source not found.");
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("revision"), Source->Revision.ToString(EGuidFormats::DigitsWithHyphens));
	Result->SetStringField(TEXT("renderMode"), StaticEnum<EVoxelAssetRenderMode>()->GetNameStringByValue(static_cast<int64>(Source->GetRenderMode())));
	Result->SetObjectField(TEXT("data"), FJsonObjectConverter::UStructToJsonObject(Source->Data));
	FString Json;
	if (!FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json))) return TEXT("Error: cannot serialize voxel source.");
	return Json;
}

FString UVoxelAssetEditorToolset::CopySourceData(const FString& SourcePath, const FString& ExpectedSourceRevision, const FString& TargetPath, const FString& ExpectedTargetRevision)
{
	const UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	UVoxelAsset* Target = LoadObject<UVoxelAsset>(nullptr, *TargetPath);
	FGuid SourceRevision;
	FGuid TargetRevision;
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor || !Source || !Target || Source == Target ||
		!FGuid::Parse(ExpectedSourceRevision, SourceRevision) || !FGuid::Parse(ExpectedTargetRevision, TargetRevision) ||
		Source->GetRenderMode() != Target->GetRenderMode() || Source->Revision != SourceRevision || Target->Revision != TargetRevision || Source->GetOutermost()->IsDirty() ||
		Target->LastBuild.Id.IsValid() || Target->GenericPublication.TargetAsset)
	{
		return TEXT("Error: use a saved source and an unbound target with current revisions and PIE stopped.");
	}
	FString Error;
	if (!FVoxelAssetEditing::ValidateManagedPaths(*Source, Error) || !FVoxelAssetEditing::ValidateUniqueIdentity(*Source, Error) ||
		!FVoxelAssetEditing::ValidateUniqueIdentity(*Target, Error)) return TEXT("Error: ") + Error;
	FVoxelAssetData Candidate = Source->Data;
	Candidate.Id = Target->Data.Id;
	Candidate.Name = Target->GetFName();
	Target->SetManagedPaths(Candidate);
	if (!FVoxelAssetEditing::ValidateForMode(Candidate, Target->GetRenderMode(), Error) || !FVoxelAssetEditing::ValidateManagedPaths(*Target, Candidate, Error))
		return TEXT("Error: copied source failed validation: ") + Error;
	const FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetEditorToolset", "CopySourceData", "Copy voxel source data"));
	Target->Modify();
	Target->Data = MoveTemp(Candidate);
	Target->History = Source->History;
	Target->ThumbnailFraming = Source->ThumbnailFraming;
	Target->Revision = FGuid::NewGuid();
	Target->MarkPackageDirty();
	Target->PostEditChange();
	return TEXT("Copied source data; save and build the target. Revision: ") + Target->Revision.ToString(EGuidFormats::DigitsWithHyphens);
}

FString UVoxelAssetEditorToolset::ExportSnapshot(const FString& SourcePath, const FString& Filename, bool bCompress)
{
	const UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!Source || Filename.IsEmpty()) return TEXT("Error: provide an existing voxel source and a snapshot filename.");
	FString Error;
	return FVoxelAssetEditing::ExportJson(*Source, Filename, Error, bCompress) ? TEXT("Snapshot exported: ") + Filename : TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::ImportSnapshot(const FString& SourcePath, const FString& ExpectedRevision, const FString& Filename)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Revision != Source->Revision)
	{
		return TEXT("Error: source is missing or its revision changed; read it again before importing.");
	}
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: import snapshots with PIE and simulation stopped.");
	}
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (Editors)
	{
		for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor") && !static_cast<FVoxelAssetToolkit*>(Instance)->CanModify())
			{
				return TEXT("Error: finish the active voxel editor operation before importing.");
			}
		}
	}
	FString Error;
	return FVoxelAssetEditing::ImportJson(*Source, Filename, Error)
		? TEXT("Snapshot imported; save the source. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens)
		: TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::ImportPolygonAssembly(const FString& SourcePath, const FString& ExpectedRevision, const FString& Filename)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Filename.IsEmpty())
	{
		return TEXT("Error: provide a source, current revision and assembly manifest filename.");
	}
	FString Error;
	if (!VoxelAssetEditorToolsetPrivate::CanImportPolygonData(*Source, Error))
	{
		return TEXT("Error: ") + Error;
	}
	return FVoxelAssetEditing::ImportPolygonAssembly(*Source, Revision, Filename, Error)
		? TEXT("Polygon assembly imported; save the source. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens)
		: TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::ImportPolygonSurface(const FString& SourcePath, const FString& ExpectedRevision, const FString& PartId,
	const FString& Filename, const FString& PaletteId)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	FGuid Part;
	FGuid Palette;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || !FGuid::Parse(PartId, Part) ||
		(!PaletteId.IsEmpty() && (!FGuid::Parse(PaletteId, Palette) || !Palette.IsValid())))
	{
		return TEXT("Error: provide a source, current revision, part GUID and optional palette GUID.");
	}
	FString Error;
	if (!VoxelAssetEditorToolsetPrivate::CanImportPolygonData(*Source, Error))
	{
		return TEXT("Error: ") + Error;
	}
	return FVoxelAssetEditing::ImportPolygonSurface(*Source, Revision, Part, Filename, Palette, Error)
		? TEXT("Polygon surface imported; save and build the source. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens)
		: TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::ExportPolygonSurface(const FString& SourcePath, const FString& PartId, const FString& Filename)
{
	const UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Part;
	if (!Source || !FGuid::Parse(PartId, Part) || Filename.IsEmpty())
	{
		return TEXT("Error: provide a source, part GUID and output filename.");
	}
	FString Error;
	return FVoxelAssetEditing::ExportPolygonSurface(*Source, Part, Filename, Error)
		? TEXT("Polygon surface exported: ") + Filename : TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::ImportPolygonWeights(const FString& SourcePath, const FString& ExpectedRevision,
	const FString& PartId, const FString& Filename)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	FGuid Part;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || !FGuid::Parse(PartId, Part) || Filename.IsEmpty())
	{
		return TEXT("Error: provide a source, current revision, part GUID and weights filename.");
	}
	FString Error;
	if (!VoxelAssetEditorToolsetPrivate::CanImportPolygonData(*Source, Error))
	{
		return TEXT("Error: ") + Error;
	}
	return FVoxelAssetEditing::ImportPolygonWeights(*Source, Revision, Part, Filename, Error)
		? TEXT("Vertex weights imported; save and build the source. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens)
		: TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::ExportPolygonWeights(const FString& SourcePath, const FString& PartId, const FString& Filename)
{
	const UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Part;
	if (!Source || !FGuid::Parse(PartId, Part) || Filename.IsEmpty())
	{
		return TEXT("Error: provide a source, part GUID and output filename.");
	}
	FString Error;
	return FVoxelAssetEditing::ExportPolygonWeights(*Source, Part, Filename, Error)
		? TEXT("Vertex weights exported: ") + Filename : TEXT("Error: ") + Error;
}

FString UVoxelAssetEditorToolset::FindSourceByGuid(const FString& SourceGuid)
{
	FGuid Id;
	if (!FGuid::Parse(SourceGuid, Id) || !Id.IsValid()) return TEXT("Error: provide a valid voxel source GUID.");
	TArray<FSoftObjectPath> Matches;
	FString Error;
	if (!FVoxelAssetEditing::FindIdentityAssets(Id, Matches, Error)) return TEXT("Error: ") + Error;
	if (Matches.IsEmpty()) return TEXT("Error: no voxel source has that GUID.");
	if (Matches.Num() != 1) return TEXT("Error: multiple voxel sources share that GUID; resolve the identity conflict.");
	const UVoxelAsset* Source = Cast<UVoxelAsset>(Matches[0].TryLoad());
	if (!Source) return TEXT("Error: the voxel source could not be loaded.");
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("sourcePath"), Source->GetPathName());
	Result->SetStringField(TEXT("guid"), Id.ToString(EGuidFormats::Digits));
	Result->SetStringField(TEXT("managedDirectory"), Source->GetManagedRoot() / Id.ToString(EGuidFormats::Digits));
	FString Json;
	if (!FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json))) return TEXT("Error: cannot serialize the voxel source location.");
	return Json;
}

FString UVoxelAssetEditorToolset::ApplyEdits(const FString& SourcePath, const FString& ExpectedRevision, const FString& EditsJson)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Revision != Source->Revision)
	{
		return TEXT("Error: source is missing or its revision changed; read it again before editing.");
	}
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: edit voxel source with PIE and simulation stopped.");
	}
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (Editors)
	{
		for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor") && !static_cast<FVoxelAssetToolkit*>(Instance)->CanModify())
			{
				return TEXT("Error: finish the active voxel editor operation before applying external edits.");
			}
		}
	}
	if (EditsJson.Len() > 8 * 1024 * 1024) return TEXT("Error: edit payload exceeds 8 MiB.");
	TArray<FVoxelAssetEdit> Edits;
	FString Error;
	const bool bModelProposal = EditsJson.TrimStartAndEnd().StartsWith(TEXT("{"));
	if (bModelProposal)
	{
		TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
		FString Summary;
		if (!FVoxelAssetAIContract::Parse(EditsJson, Groups, Summary, Error)) return TEXT("Error: ") + Error;
		for (const TSharedPtr<FVoxelAssetAIGroup>& Group : Groups) Edits.Append(Group->Edits);
		FVoxelAssetAIContract::PreserveProtectedFields(Source->Data, Edits);
	}
	else
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(EditsJson), Values) || Values.IsEmpty() || Values.Num() > FVoxelAssetLimits().MaxOperations)
		{
			return TEXT("Error: expected a nonempty bounded JSON array of voxel edit operations.");
		}
		Edits.Reserve(Values.Num());
		for (const TSharedPtr<FJsonValue>& Value : Values)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FVoxelAssetEdit& Edit = Edits.AddDefaulted_GetRef();
			if (!Value.IsValid() || !Value->TryGetObject(Object) || !FJsonObjectConverter::JsonObjectToUStruct(Object->ToSharedRef(), FVoxelAssetEdit::StaticStruct(), &Edit, 0, 0))
			{
				return TEXT("Error: an edit operation could not be decoded.");
			}
		}
	}
	FVoxelAssetData Candidate;
	if (Edits.ContainsByPredicate([Source](const FVoxelAssetEdit& Edit) { return !FVoxelAssetEditing::SupportsEdit(Source->GetRenderMode(), Edit.Type); }))
	{
		return TEXT("Error: the edit is unavailable in this asset's creation mode.");
	}
	if (!FVoxelAssetEditing::Stage(Source->Data, Edits, Candidate, Error) ||
		(bModelProposal && !FVoxelAssetAIContract::CheckScope(Source->Data, Candidate, EVoxelAssetAIScope::Content, FGuid(), Error)) ||
		!FVoxelAssetEditing::Commit(*Source, Revision, Candidate, FText::FromString(TEXT("Edit voxel asset")), Error))
	{
		return TEXT("Error: ") + Error;
	}
	return TEXT("Edits applied; save the source asset, then build it. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens);
}

FString UVoxelAssetEditorToolset::SetStaticLOD(const FString& SourcePath, const FString& ExpectedRevision,
	const TArray<float>& TriangleRatios, const TArray<float>& ScreenSizes, bool bEnableStaticFoliageWind)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Revision != Source->Revision)
	{
		return TEXT("Error: source is missing or its revision changed; read it again before editing.");
	}
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: edit voxel source with PIE and simulation stopped.");
	}
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (Editors)
	{
		for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor") && !static_cast<FVoxelAssetToolkit*>(Instance)->CanModify())
			{
				return TEXT("Error: finish the active voxel editor operation before applying external edits.");
			}
		}
	}
	FVoxelAssetData Candidate = Source->Data;
	Candidate.LOD.StaticTriangleRatios = TriangleRatios;
	Candidate.LOD.StaticScreenSizes = ScreenSizes;
	Candidate.bStaticFoliageWind |= bEnableStaticFoliageWind;
	FString Error;
	if (!FVoxelAssetGeometryTools::ValidateLOD(Candidate.LOD, Error) ||
		!FVoxelAssetEditing::Commit(*Source, Revision, Candidate, FText::FromString(TEXT("Edit Voxel LOD Settings")), Error))
	{
		return TEXT("Error: ") + Error;
	}
	if (!FVoxelAssetEditing::SaveRecovery(*Source, Error))
	{
		return TEXT("LOD updated, but recovery could not be saved: ") + Error;
	}
	return TEXT("LOD updated; save the source asset, then build it. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens);
}

FString UVoxelAssetEditorToolset::SetPartTransform(const FString& SourcePath, const FString& ExpectedRevision, const FString& PartId, FTransform Transform)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	FGuid Id;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Revision != Source->Revision || !FGuid::Parse(PartId, Id))
	{
		return TEXT("Error: source, revision or part ID is invalid; read the source again before editing.");
	}
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: edit voxel source with PIE and simulation stopped.");
	}
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (Editors)
	{
		for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor") && !static_cast<FVoxelAssetToolkit*>(Instance)->CanModify())
			{
				return TEXT("Error: finish the active voxel editor operation before applying external edits.");
			}
		}
	}
	FVoxelAssetData Candidate = Source->Data;
	FVoxelAssetPart* Part = Candidate.Parts.FindByPredicate([&Id](const FVoxelAssetPart& Entry) { return Entry.Id == Id; });
	if (!Part)
	{
		return TEXT("Error: the requested part does not exist.");
	}
	Part->LocalTransform = Transform;
	FString Error;
	if (!FVoxelAssetEditing::Commit(*Source, Revision, Candidate, FText::FromString(TEXT("Edit Voxel Part Transform")), Error))
	{
		return TEXT("Error: ") + Error;
	}
	if (!FVoxelAssetEditing::SaveRecovery(*Source, Error))
	{
		return TEXT("Part transform updated, but recovery could not be saved: ") + Error;
	}
	return TEXT("Part transform updated; save the source asset, then build it. Revision: ") + Source->Revision.ToString(EGuidFormats::DigitsWithHyphens);
}

FString UVoxelAssetEditorToolset::BuildSource(const FString& SourcePath)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!Source || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: source is missing or the editor is in PIE or simulation.");
	}
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!Editors) return TEXT("Error: the asset editor subsystem is unavailable.");
	auto FindVoxelEditor = [Editors, Source]() -> FVoxelAssetToolkit*
	{
		for (IAssetEditorInstance* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (Instance && Instance->GetEditorName() == TEXT("VoxelAssetEditor")) return static_cast<FVoxelAssetToolkit*>(Instance);
		}
		return nullptr;
	};
	FVoxelAssetToolkit* Toolkit = FindVoxelEditor();
	const bool bOpenedForBuild = Toolkit == nullptr;
	if (!Toolkit)
	{
		if (!Editors->OpenEditorForAsset(Source)) return TEXT("Error: the voxel asset editor could not be opened.");
		Toolkit = FindVoxelEditor();
	}
	if (!Toolkit || !Toolkit->CanModify()) return TEXT("Error: finish the active voxel editor operation before building.");
	const FGuid PreviousBuild = Source->LastBuild.Id;
	const FString PreviousOutput = Toolkit->Output;
	Toolkit->Build();
	if (Source->LastBuild.Id.IsValid() && Source->LastBuild.Id != PreviousBuild && Source->LastBuild.bSaved &&
		Source->LastBuild.SourceHash == FVoxelAssetBaker::SourceFingerprint(*Source))
	{
		const FString Result = TEXT("Built and saved voxel source: ") + Source->GetPathName() + TEXT("; build: ") + Source->LastBuild.Id.ToString(EGuidFormats::DigitsWithHyphens);
		if (bOpenedForBuild) Editors->CloseAllEditorsForAsset(Source);
		return Result;
	}
	// Keep the beginning of this build's output: the actual failure precedes
	// the list of partially created products and can otherwise be truncated.
	const FString BuildOutput = Toolkit->Output.StartsWith(PreviousOutput)
		? Toolkit->Output.RightChop(PreviousOutput.Len()) : Toolkit->Output;
	return TEXT("Error: voxel build did not complete. Editor output: ") + BuildOutput.Left(4096);
}

FString UVoxelAssetEditorToolset::ConfigurePublication(const FString& SourcePath, const FString& ExpectedRevision, const FString& AssetName, const FString& RelativePath, const FString& AssetClassPath)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	FGuid Revision;
	if (!Source || !FGuid::Parse(ExpectedRevision, Revision) || Source->Revision != Revision)
	{
		return TEXT("Error: source is missing or its revision changed; read it again before editing.");
	}
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return TEXT("Error: configure publication with PIE and simulation stopped.");
	}
	if (AssetName.IsEmpty() || RelativePath.StartsWith(TEXT("/")) || RelativePath.Contains(TEXT("\\")) || RelativePath.Contains(TEXT("..")))
	{
		return TEXT("Error: provide an asset name and a relative publication path without parent segments.");
	}
	UClass* AssetClass = AssetClassPath.IsEmpty() ? nullptr : LoadObject<UClass>(nullptr, *AssetClassPath);
	if (!Source->GenericPublication.TargetAsset)
	{
		const TArray<UClass*> Allowed = FAssetCreator::GetPublicationAssetClasses();
		if (!AssetClass || AssetClass->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists) ||
			!Allowed.ContainsByPredicate([AssetClass](const UClass* Base) { return AssetClass->IsChildOf(Base); }))
		{
			return TEXT("Error: choose a concrete publication class supported by the publisher.");
		}
	}
	FVoxelAssetPublicationSettings Settings = Source->GenericPublication;
	Settings.AssetName = FName(*AssetName);
	Settings.RelativePath = RelativePath;
	if (!Settings.TargetAsset) Settings.AssetClass = AssetClass;
	const FVoxelAssetPublicationSettings Previous = Source->GenericPublication;
	if (FAssetCreator::GetTargetPackage(*Source, Settings).IsEmpty()) return TEXT("Error: the publication name or path is invalid for this content mount.");
	if (FVoxelAssetPublicationSettings::StaticStruct()->CompareScriptStruct(&Previous, &Settings, 0)) return TEXT("Publication settings are unchanged.");
	const FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetEditorToolset", "ConfigurePublication", "Configure voxel publication"));
	Source->Modify();
	Source->GenericPublication = MoveTemp(Settings);
	Source->Revision = FGuid::NewGuid();
	Source->MarkPackageDirty();
	Source->PostEditChange();
	return TEXT("Publication settings applied; save the source before publishing.");
}

FString UVoxelAssetEditorToolset::BindPublicationTarget(const FString& SourcePath, const FString& ExpectedRevision, const FString& TargetPath)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	UObject* Target = LoadObject<UObject>(nullptr, *TargetPath);
	FGuid Revision;
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor || !Source || !Target ||
		!FGuid::Parse(ExpectedRevision, Revision) || Source->Revision != Revision || !Target->IsAsset() ||
		Target->GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(Target->GetOutermost()->GetName()) ||
		!Source->IsPublicationPath(Target->GetOutermost()->GetName()))
	{
		return TEXT("Error: provide the current source and a saved publication target in the same content mount with PIE stopped.");
	}
	const TArray<UClass*> Allowed = FAssetCreator::GetPublicationAssetClasses();
	if (!Allowed.ContainsByPredicate([Target](const UClass* Base) { return Target->IsA(Base); }))
		return TEXT("Error: the publication target class is not supported.");
	const FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetEditorToolset", "BindPublicationTarget", "Bind voxel publication target"));
	Source->Modify();
	Source->GenericPublication.TargetAsset = Target;
	Source->GenericPublication.AssetClass = Target->GetClass();
	Source->Revision = FGuid::NewGuid();
	Source->MarkPackageDirty();
	Source->PostEditChange();
	return TEXT("Publication target bound; save the source before publishing.");
}

FString UVoxelAssetEditorToolset::PublishSource(const FString& SourcePath)
{
	UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!Source) return TEXT("Error: voxel source not found.");
	FString Report;
	return FAssetCreator::Publish(*Source, Report) ? TEXT("Published: ") + Report : TEXT("Error: ") + Report;
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetEditorToolsetCreateTest, "WHFramework.VoxelAsset.EditorToolset.CreateSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetEditorToolsetFindIdentityTest, "WHFramework.VoxelAsset.EditorToolset.FindIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetEditorToolsetFindIdentityTest::RunTest(const FString& Parameters)
{
	const FString Name = TEXT("VA_Identity_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelToolsetTests/") + Name));
	UVoxelAsset* Source = NewObject<UVoxelAsset>(Package, *Name, RF_Public | RF_Standalone);
	Source->InitializeNewAsset();
	const FString Guid = Source->Data.Id.ToString(EGuidFormats::Digits);
	TSharedPtr<FJsonObject> Result;
	TestTrue(TEXT("An unsaved source can be found by GUID"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(UVoxelAssetEditorToolset::FindSourceByGuid(Guid)), Result) && Result.IsValid());
	if (Result.IsValid())
	{
		TestEqual(TEXT("The result identifies the source"), Result->GetStringField(TEXT("sourcePath")), Source->GetPathName());
		TestEqual(TEXT("The result identifies its managed directory"), Result->GetStringField(TEXT("managedDirectory")), Source->GetManagedRoot() / Guid);
	}
	const FString DuplicateName = Name + TEXT("_Duplicate");
	UPackage* DuplicatePackage = CreatePackage(*(TEXT("/Game/VoxelToolsetTests/") + DuplicateName));
	UVoxelAsset* Duplicate = NewObject<UVoxelAsset>(DuplicatePackage, *DuplicateName, RF_Public | RF_Standalone);
	Duplicate->InitializeNewAsset();
	Duplicate->Data.Id = Source->Data.Id;
	TestTrue(TEXT("Conflicting sources are not resolved arbitrarily"), UVoxelAssetEditorToolset::FindSourceByGuid(Guid).StartsWith(TEXT("Error:")));
	Duplicate->Data.Id = FGuid::NewGuid();
	TestFalse(TEXT("A changed in-memory identity no longer conflicts"), UVoxelAssetEditorToolset::FindSourceByGuid(Guid).StartsWith(TEXT("Error:")));
	TestTrue(TEXT("Invalid identities are rejected"), UVoxelAssetEditorToolset::FindSourceByGuid(TEXT("invalid")).StartsWith(TEXT("Error:")));
	Source->ClearFlags(RF_Public | RF_Standalone);
	Duplicate->ClearFlags(RF_Public | RF_Standalone);
	return true;
}

bool FVoxelAssetEditorToolsetCreateTest::RunTest(const FString& Parameters)
{
	const FString Name = TEXT("VA_Source_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Folder = TEXT("/WHFramework/VoxelEditorTests");
	TestTrue(TEXT("Invalid names are rejected"), UVoxelAssetEditorToolset::CreateSource(Folder, TEXT("InvalidName"), FString()).StartsWith(TEXT("Error:")));
	TestTrue(TEXT("Unrelated classes are rejected"), UVoxelAssetEditorToolset::CreateSource(Folder, Name, TEXT("/Script/CoreUObject.Object")).StartsWith(TEXT("Error:")));
	const FString Created = UVoxelAssetEditorToolset::CreateSource(Folder, Name, FString());
	TestTrue(TEXT("The framework source is created"), Created.StartsWith(TEXT("Created unsaved voxel source:")));
	UVoxelAsset* Asset = LoadObject<UVoxelAsset>(nullptr, *(Folder / Name + TEXT(".") + Name));
	if (!TestNotNull(TEXT("The new source is loadable"), Asset)) return false;
	TestTrue(TEXT("The standard factory initializes a unique source and editable part"), Asset->Data.Id.IsValid() && Asset->Revision.IsValid() && Asset->Data.Parts.Num() == 1);
	TestTrue(TEXT("The source uses its own plugin mount"), Asset->GetManagedRoot() == TEXT("/WHFramework/__ExternalAsset__/Voxels"));
	TestTrue(TEXT("The new package is dirty and unsaved"), Asset->GetOutermost()->IsDirty());
	TestTrue(TEXT("Existing packages are not overwritten"), UVoxelAssetEditorToolset::CreateSource(Folder, Name, FString()).StartsWith(TEXT("Error:")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetEditorToolsetRevisionTest, "WHFramework.VoxelAsset.EditorToolset.Revision", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetEditorToolsetRevisionTest::RunTest(const FString& Parameters)
{
	const FString PackageName = TEXT("/Game/VoxelToolsetTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, TEXT("VA_EditorToolset"), RF_Transactional));
	Source->InitializeNewAsset();
	if (!TestFalse(TEXT("New source has a palette"), Source->Data.Palette.IsEmpty())) return false;

	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPalette;
	Edit.Palette = Source->Data.Palette[0];
	Edit.Palette.Color = FLinearColor::Red;
	TArray<TSharedPtr<FJsonValue>> Values;
	Values.Add(MakeShared<FJsonValueObject>(FJsonObjectConverter::UStructToJsonObject(Edit)));
	FString Json;
	if (!TestTrue(TEXT("Serialize an edit operation"), FJsonSerializer::Serialize(Values, TJsonWriterFactory<>::Create(&Json)))) return false;
	const FString Revision = Source->Revision.ToString(EGuidFormats::DigitsWithHyphens);
	const FString Result = UVoxelAssetEditorToolset::ApplyEdits(Source->GetPathName(), Revision, Json);
	TestTrue(TEXT("Current revision accepts a valid edit"), Result.StartsWith(TEXT("Edits applied")));
	TestTrue(TEXT("The source palette changes"), Source->Data.Palette[0].Color.Equals(FLinearColor::Red));
	const FGuid ChangedRevision = Source->Revision;
	const FString StaleResult = UVoxelAssetEditorToolset::ApplyEdits(Source->GetPathName(), Revision, Json);
	TestTrue(TEXT("Stale revision is rejected"), StaleResult.StartsWith(TEXT("Error:")));
	TestEqual(TEXT("Rejected edit preserves the current revision"), Source->Revision, ChangedRevision);
	Source->Data.Palette[0].bLocked = true;
	Edit.Palette = Source->Data.Palette[0];
	Edit.Palette.Color = FLinearColor::Blue;
	Values.Reset();
	Values.Add(MakeShared<FJsonValueObject>(FJsonObjectConverter::UStructToJsonObject(Edit)));
	Json.Reset();
	if (!TestTrue(TEXT("Serialize an edit of locked content"), FJsonSerializer::Serialize(Values, TJsonWriterFactory<>::Create(&Json)))) return false;
	const FString LockedResult = UVoxelAssetEditorToolset::ApplyEdits(Source->GetPathName(), ChangedRevision.ToString(EGuidFormats::DigitsWithHyphens), Json);
	TestTrue(TEXT("Changes to locked content are rejected"), LockedResult.StartsWith(TEXT("Error:")));
	TestTrue(TEXT("Rejected edit preserves locked palette color"), Source->Data.Palette[0].Color.Equals(FLinearColor::Red));
	TestEqual(TEXT("Locked edit preserves the revision"), Source->Revision, ChangedRevision);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetEditorToolsetProposalTest, "WHFramework.VoxelAsset.EditorToolset.ModelProposal", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetEditorToolsetProposalTest::RunTest(const FString& Parameters)
{
	const FString PackageName = TEXT("/Game/VoxelToolsetTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, TEXT("VA_Proposal"), RF_Transactional));
	Source->InitializeNewAsset();
	if (!TestFalse(TEXT("A source has an editable part"), Source->Data.Parts.IsEmpty()) ||
		!TestFalse(TEXT("A source has a palette"), Source->Data.Palette.IsEmpty())) return false;
	const FString Revision = Source->Revision.ToString(EGuidFormats::DigitsWithHyphens);
	const FString Proposal = FString::Printf(TEXT(R"JSON({"Summary":"one cell","Groups":[{"Summary":"fill","Edits":[{"Type":"FillBox","Target":"%s","Secondary":"%s","Minimum":{"X":0,"Y":0,"Z":0},"Maximum":{"X":0,"Y":0,"Z":0}}]}]})JSON"),
		*Source->Data.Parts[0].Id.ToString(EGuidFormats::DigitsWithHyphens), *Source->Data.Palette[0].Id.ToString(EGuidFormats::DigitsWithHyphens));
	TestTrue(TEXT("A model proposal can be submitted through the shared tool"), UVoxelAssetEditorToolset::ApplyEdits(Source->GetPathName(), Revision, Proposal).StartsWith(TEXT("Edits applied")));
	TestEqual(TEXT("The proposal updates the source geometry"), Source->Data.Parts[0].Cells.Num(), 1);
	TestTrue(TEXT("Reusing the captured revision is rejected"), UVoxelAssetEditorToolset::ApplyEdits(Source->GetPathName(), Revision, Proposal).StartsWith(TEXT("Error:")));
	const FGuid CurrentRevision = Source->Revision;
	const FString Unsupported = Proposal.Replace(TEXT("\"FillBox\""), TEXT("\"SetPaths\""));
	TestTrue(TEXT("Model-only restrictions reject unsupported commands"), UVoxelAssetEditorToolset::ApplyEdits(Source->GetPathName(), CurrentRevision.ToString(EGuidFormats::DigitsWithHyphens), Unsupported).StartsWith(TEXT("Error:")));
	TestEqual(TEXT("Rejected proposal preserves the source revision"), Source->Revision, CurrentRevision);
	return true;
}
#endif

FString UVoxelAssetEditorToolset::CreateAssets(const FString& RequestsJson, bool bExecute)
{
	return FAssetCreationPlan::RunBatch(RequestsJson, bExecute);
}

FString UVoxelAssetEditorToolset::GetCreationRecord(const FString& TargetPath)
{
	UObject* Target = FSoftObjectPath(TargetPath).TryLoad();
	if (!Target) return TEXT("Error: definition is unavailable: ") + TargetPath;
	const FString& Record = Target->GetOutermost()->GetMetaData().GetValue(Target, TEXT("AssetCreatorRecord"));
	return Record.IsEmpty() ? TEXT("Error: definition has no saved creation record: ") + TargetPath : Record;
}
