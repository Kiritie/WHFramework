#include "Voxel/VoxelSceneEditorToolset.h"

#include "Ability/Inventory/InventoryModule.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"
#include "Voxel/Prefabs/VoxelPrefabEditCapture.h"
#include "Voxel/Prefabs/Data/VoxelPrefabData.h"
#include "ScopedTransaction.h"
#include "Voxel/Runtime/VoxelOverlaySnapshot.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/VoxelModule.h"
#include "Voxel/Voxels/VoxelItemBridge.h"

namespace VoxelSceneEditorToolset
{
	struct FRead
	{
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<UVoxelModule> Voxel;
		TWeakObjectPtr<UInventoryModule> Inventory;
		FGuid InventoryEpoch;
		uint64 VoxelEpoch = 0;
		uint64 RegistryHash = 0;
		uint64 ContentRevision = 0;
		TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry;
		TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Snapshot;
		TSharedPtr<FVoxelPrefabEditCapture, ESPMode::ThreadSafe> Job;
		TArray<FVoxelCellEdit> Cells;
		FString Error;
		bool bDone = false;
	};

	TMap<FGuid, TSharedPtr<FRead>> Reads;

	UWorld* FindWorld(int32 Instance)
	{
		if (!GEditor) return nullptr;
		UWorld* World = nullptr;
		for (const FWorldContext& Context : GEditor->GetWorldContexts())
		{
			if (Context.WorldType != EWorldType::PIE || Context.PIEInstance != Instance) continue;
			if (World) return nullptr;
			World = Context.World();
		}
		return World;
	}

	bool IsCurrent(const FRead& Read)
	{
		const UWorld* World = Read.World.Get();
		const UVoxelModule* Voxel = Read.Voxel.Get();
		const UInventoryModule* Inventory = Read.Inventory.Get();
		const auto Registry = Voxel ? Voxel->GetRegistry() : nullptr;
		return World && !World->bIsTearingDown && Voxel && Voxel->IsReady() && Voxel->GetRuntime() &&
			Voxel->GetWorldEpoch() == Read.VoxelEpoch && Voxel->GetRuntime()->GetContentRevision() == Read.ContentRevision &&
			Inventory && Inventory->IsReady() && Inventory->GetWorldEpoch() == Read.InventoryEpoch && Registry && Registry->Hash == Read.RegistryHash;
	}
}

FString UVoxelSceneEditorToolset::DescribeScene(int32 Instance)
{
	if (!GEditor || !IsInGameThread()) return TEXT("Error: a running editor game thread is required.");
	UWorld* World = VoxelSceneEditorToolset::FindWorld(Instance);
	UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
	const auto Registry = Voxel ? Voxel->GetRegistry() : nullptr;
	if (!World || World->bIsTearingDown || World->GetNetMode() != NM_Standalone || !Voxel || !Voxel->IsAuthority() || !Voxel->IsReady() ||
		!Inventory || !Inventory->IsReady() || !Registry || !Voxel->GetRuntime())
	{
		return TEXT("Error: the specified standalone PIE voxel world is not ready.");
	}
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("world"), World->GetPathName());
	Result->SetStringField(TEXT("inventoryWorldEpoch"), Inventory->GetWorldEpoch().ToString(EGuidFormats::DigitsWithHyphens));
	Result->SetStringField(TEXT("voxelWorldEpoch"), LexToString(Voxel->GetWorldEpoch()));
	Result->SetStringField(TEXT("registryHash"), LexToString(Registry->Hash));
	Result->SetStringField(TEXT("contentRevision"), LexToString(Voxel->GetRuntime()->GetContentRevision()));
	Result->SetNumberField(TEXT("maxCells"), 4096);
	Result->SetNumberField(TEXT("maxDistinctTypes"), 256);
	Result->SetStringField(TEXT("editFormat"), TEXT("{\"Summary\":\"description\",\"Cells\":[{\"X\":0,\"Y\":0,\"Z\":0,\"Type\":\"Voxel:AssetName\",\"State\":0}]}; coordinates are absolute, Type is a registered asset ID or air."));
	Result->SetStringField(TEXT("stateExamplesNote"), TEXT("Valid state examples are not necessarily exhaustive; all submitted states are checked against the registry."));
	TArray<TSharedPtr<FJsonValue>> Blocks;
	TArray<FPrimaryAssetId> AllowedTypes;
	TMap<EVoxelShapeKind, TArray<uint16>> SharedShapeStates;
	for (const FVoxelRuntimeDefinition& Definition : Registry->Definitions)
	{
		if (!Definition.AssetID.IsValid() || Definition.TypeId == VoxelBlock::Air) continue;
		const TSharedRef<FJsonObject> Block = MakeShared<FJsonObject>();
		Block->SetStringField(TEXT("id"), Definition.AssetID.ToString());
		Block->SetStringField(TEXT("blockName"), Definition.BlockName.ToString());
		Block->SetStringField(TEXT("shape"), StaticEnum<EVoxelShapeKind>()->GetNameStringByValue(static_cast<int64>(Definition.Shape)));
		Block->SetBoolField(TEXT("solid"), Definition.bSolid);
		Block->SetBoolField(TEXT("replaceable"), Definition.bReplaceable);
		const bool bPlainBlock = Definition.EntityKind == 0;
		Block->SetBoolField(TEXT("plainBlock"), bPlainBlock);
		if (bPlainBlock)
		{
			AllowedTypes.Add(Definition.AssetID);
			TArray<uint16> Examples;
			TArray<uint16>* Cached = SharedShapeStates.Find(Definition.Shape);
			if (!Cached) Cached = &SharedShapeStates.Add(Definition.Shape, FVoxelSceneEditing::GetValidStateExamples(*Registry, Definition));
			Examples = *Cached;
			TArray<TSharedPtr<FJsonValue>> States;
			for (const uint16 State : Examples) States.Add(MakeShared<FJsonValueNumber>(State));
			Block->SetBoolField(TEXT("defaultStateValid"), Registry->IsValid(FVoxelBlockState{Definition.TypeId, 0}));
			Block->SetArrayField(TEXT("validStateExamples"), States);
		}
		Blocks.Add(MakeShared<FJsonValueObject>(Block));
	}
	Result->SetArrayField(TEXT("blocks"), Blocks);
	FString SchemaJson;
	TSharedPtr<FJsonObject> Schema;
	if (!FVoxelSceneEditing::BuildSchema(AllowedTypes, SchemaJson) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(SchemaJson), Schema) || !Schema.IsValid())
		return TEXT("Error: scene edit schema could not be serialized.");
	Result->SetObjectField(TEXT("editSchema"), Schema);
	FString Json;
	if (!FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json))) return TEXT("Error: scene information could not be serialized.");
	return Json;
}

FString UVoxelSceneEditorToolset::StartSceneRead(int32 Instance)
{
	using namespace VoxelSceneEditorToolset;
	if (!IsInGameThread()) return TEXT("Error: scene reads must start on the game thread.");
	for (auto It = Reads.CreateIterator(); It; ++It)
	{
		if (!IsCurrent(*It.Value()))
		{
			if (It.Value()->Job) It.Value()->Job->Cancel();
			It.RemoveCurrent();
		}
	}
	if (Reads.Num() >= 2) return TEXT("Error: close an existing scene read before starting another.");
	UWorld* World = FindWorld(Instance);
	UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
	const auto Registry = Voxel ? Voxel->GetRegistry() : nullptr;
	if (!World || World->bIsTearingDown || World->GetNetMode() != NM_Standalone || !Voxel || !Voxel->IsAuthority() || !Voxel->IsReady() ||
		!Inventory || !Inventory->IsReady() || !Registry || !Voxel->GetRuntime())
	{
		return TEXT("Error: the specified standalone PIE voxel world is not ready.");
	}
	const TSharedRef<FRead> Read = MakeShared<FRead>();
	Read->World = World;
	Read->Voxel = Voxel;
	Read->Inventory = Inventory;
	Read->InventoryEpoch = Inventory->GetWorldEpoch();
	Read->VoxelEpoch = Voxel->GetWorldEpoch();
	Read->RegistryHash = Registry->Hash;
	Read->ContentRevision = Voxel->GetRuntime()->GetContentRevision();
	Read->Registry = Registry;
	for (const FVoxelRuntimeDefinition& Definition : Registry->Definitions)
	{

	}
	const FGuid Id = FGuid::NewGuid();
	const TWeakPtr<FRead> WeakRead = Read;
	FString Error;
	Read->Job = FVoxelPrefabEditCapture::Start(*Voxel, [WeakRead](bool bSuccess, TArray<FVoxelCellEdit> Cells,
		TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Snapshot, FString Error)
	{
		const TSharedPtr<FRead> Current = WeakRead.Pin();
		if (!Current) return;
		Current->Job.Reset();
		Current->bDone = true;
		if (!bSuccess || !Snapshot || !IsCurrent(*Current))
		{
			Current->Error = Error.IsEmpty() ? TEXT("The world changed while reading scene data.") : MoveTemp(Error);
			return;
		}
		Current->Cells = MoveTemp(Cells);
		Current->Snapshot = MoveTemp(Snapshot);
	}, Error);
	if (!Read->Job) return TEXT("Error: ") + Error;
	Reads.Add(Id, Read);
	return Id.ToString(EGuidFormats::DigitsWithHyphens);
}

FString UVoxelSceneEditorToolset::ReadScenePage(const FString& ReadId, int32 Offset, int32 Count)
{
	using namespace VoxelSceneEditorToolset;
	FGuid Id;
	if (!IsInGameThread() || !FGuid::Parse(ReadId, Id)) return TEXT("Error: invalid scene read ID.");
	const TSharedPtr<FRead>* Found = Reads.Find(Id);
	if (!Found) return TEXT("Error: scene read not found.");
	FRead& Read = **Found;
	if (!IsCurrent(Read)) return TEXT("Error: the scene changed; close this read and capture it again.");
	if (!Read.bDone) return TEXT("Pending");
	if (!Read.Error.IsEmpty()) return TEXT("Error: ") + Read.Error;
	if (Offset < 0 || Offset > Read.Cells.Num() || Count < 1 || Count > 512) return TEXT("Error: invalid page offset or size.");
	const int32 Length = FMath::Min(Count, Read.Cells.Num() - Offset);
	TArray<FVoxelCellEdit> Page;
	if (Length) Page.Append(Read.Cells.GetData() + Offset, Length);
	FVoxelSceneSnapshot Snapshot;
	FString Error;
	if (!FVoxelSceneEditing::MakeSnapshot(FIntVector::ZeroValue, 
		*Read.Registry, *Read.Snapshot, Page, Snapshot, Error)) return TEXT("Error: ") + Error;
	TSharedPtr<FJsonObject> Result;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Snapshot.Json), Result) || !Result) return TEXT("Error: cannot serialize scene page.");
	Result->SetStringField(TEXT("Encoding"), TEXT("Page of committed superflat edits at Z >= 0: [absolute X, absolute Y, absolute Z, existing type, state, protected]. Read all pages for the complete snapshot. Air denotes a removed block; unlisted cells are unknown, not necessarily air."));
	Result->SetNumberField(TEXT("offset"), Offset);
	Result->SetNumberField(TEXT("total"), Read.Cells.Num());
	Result->SetNumberField(TEXT("nextOffset"), Offset + Length);
	FString Json;
	if (!FJsonSerializer::Serialize(Result.ToSharedRef(), TJsonWriterFactory<>::Create(&Json))) return TEXT("Error: cannot serialize scene page.");
	return Json;
}

FString UVoxelSceneEditorToolset::ApplySceneEdits(const FString& ReadId, const FString& ProposalJson)
{
	using namespace VoxelSceneEditorToolset;
	FGuid Id;
	if (!IsInGameThread() || !FGuid::Parse(ReadId, Id)) return TEXT("Error: invalid scene read ID.");
	const TSharedPtr<FRead>* Found = Reads.Find(Id);
	if (!Found) return TEXT("Error: scene read not found.");
	FRead& Read = **Found;
	if (!IsCurrent(Read) || !Read.bDone || !Read.Error.IsEmpty() || !Read.Snapshot)
		return TEXT("Error: a completed, current scene read is required.");
	TSharedPtr<FJsonObject> Root;
	const TArray<TSharedPtr<FJsonValue>>* Cells = nullptr;
	if (ProposalJson.Len() > 4 * 1024 * 1024 || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ProposalJson), Root) ||
		!Root || !Root->TryGetArrayField(TEXT("Cells"), Cells) || Cells->IsEmpty() || Cells->Num() > 4096)
		return TEXT("Error: the scene proposal is malformed or exceeds its limits.");
	FVoxelSceneEditContext Context;
	Context.Min = FIntVector(-VoxelBlock::MaxAbsCoordinate, -VoxelBlock::MaxAbsCoordinate, 0);
	Context.Max = FIntVector(VoxelBlock::MaxAbsCoordinate, VoxelBlock::MaxAbsCoordinate, VoxelBlock::MaxAbsCoordinate);
	Context.bHasWorldContext = true;
	for (const TSharedPtr<FJsonValue>& Value : *Cells)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		FString Type;
		if (!Value || !Value->TryGetObject(Object) || !Object || !Object->IsValid() || !(*Object)->TryGetStringField(TEXT("Type"), Type))
			return TEXT("Error: every scene cell must specify a type.");
		double Coordinates[3];
		const TCHAR* Names[] = {TEXT("X"), TEXT("Y"), TEXT("Z")};
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (!(*Object)->TryGetNumberField(Names[Axis], Coordinates[Axis]) || !FMath::IsFinite(Coordinates[Axis]) ||
				Coordinates[Axis] < -VoxelBlock::MaxAbsCoordinate || Coordinates[Axis] >= VoxelBlock::MaxAbsCoordinate ||
				static_cast<int32>(Coordinates[Axis]) != Coordinates[Axis])
				return TEXT("Error: scene coordinates must be valid integers.");
		}
		const FIntVector Position(static_cast<int32>(Coordinates[0]), static_cast<int32>(Coordinates[1]), static_cast<int32>(Coordinates[2]));
		if (Position.Z < 0) return TEXT("Error: scene coordinates must be at or above Z = 0.");
		const FVoxelSectionKey Section = VoxelCoord::Section(Position);
		if (const FVoxelOverlaySnapshot* Overlay = Read.Snapshot->Find(FIntVector(Section.X, Section.Y, Section.Z)))
		{
			if (const FVoxelBlockState* Existing = Overlay->Blocks.Find(VoxelCoord::Linear(VoxelCoord::Local(Position))))
				Context.ObservedCells.Add(Position, *Existing);
		}
		if (Type != TEXT("air")) Context.AllowedTypes.AddUnique(FPrimaryAssetId(Type));
	}
	UVoxelModule* Voxel = Read.Voxel.Get();
	UInventoryModule* Inventory = Read.Inventory.Get();
	const auto Shapes = Voxel->GetShapes();
	if (!Shapes) return TEXT("Error: voxel shapes or scene object registry are unavailable.");
	TArray<FVoxelCellEdit> Candidate;
	FString Summary;
	FString Error;
	if (!FVoxelSceneEditing::BuildPlan(Context, *Read.Registry, *Voxel->GetRuntime(), *Shapes,
		ProposalJson, Candidate, Summary, Error)) return TEXT("Error: ") + Error;
	FVoxelSceneEditVersion Version;
	Version.InventoryWorldEpoch = Read.InventoryEpoch;
	Version.VoxelWorldEpoch = Read.VoxelEpoch;
	Version.RegistryHash = Read.RegistryHash;
	FInventoryCommandResult Result;
	if (!FVoxelSceneEditing::Submit(*Voxel, *Inventory, Version, Candidate, Result, Error))
	{
		if (Result.Code == EInventoryResultCode::ConfirmationPending)
		{
			Reads.Remove(Id);
			return TEXT("Pending: the edit was submitted; inspect the world before retrying.");
		}
		return TEXT("Error: ") + Error;
	}
	Reads.Remove(Id);
	return TEXT("Scene edits applied: ") + Summary;
}

FString UVoxelSceneEditorToolset::LoadPrefab(int32 Instance, const FString& AssetPath, FIntVector Origin)
{
	UWorld* World = VoxelSceneEditorToolset::FindWorld(Instance);
	UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	UVoxelPrefabData* Asset = LoadObject<UVoxelPrefabData>(nullptr, *AssetPath);
	FVoxelPrefabSaveData Data;
	FString Error;
	if (!World || World->GetNetMode() != NM_Standalone || !Voxel || !Voxel->IsAuthority() || !Voxel->IsReady() || !Asset)
		return TEXT("Error: a ready standalone scene and an existing prefab are required.");
	if (!Asset->DecodePlacementCells(Data, Error) || !Voxel->ApplyPrefab(Data, Origin, Error))
		return TEXT("Error: ") + Error;
	return TEXT("Prefab applied to scene.");
}

FString UVoxelSceneEditorToolset::UpdatePrefab(const FString& ReadId, const FString& AssetPath, FIntVector Origin, bool bApply)
{
	using namespace VoxelSceneEditorToolset;
	FGuid Id;
	if (!IsInGameThread() || !FGuid::Parse(ReadId, Id)) return TEXT("Error: invalid scene read ID.");
	const TSharedPtr<FRead>* Found = Reads.Find(Id);
	if (!Found) return TEXT("Error: scene read not found.");
	const FRead& Read = **Found;
	UVoxelPrefabData* Asset = LoadObject<UVoxelPrefabData>(nullptr, *AssetPath);
	UVoxelModule* Voxel = Read.Voxel.Get();
	if (!IsCurrent(Read) || !Read.bDone || !Read.Error.IsEmpty() || !Read.Snapshot || Read.Cells.IsEmpty() || !Asset || Asset->GetOutermost()->IsDirty())
		return TEXT("Error: a completed current scene read and a clean existing prefab are required.");
	FVoxelPrefabSaveData Data;
	FIntVector AssetOffset;
	FString Error;
	if (!Voxel->BuildPrefabFromEdits(Read.Cells, *Read.Snapshot, Data, Error) || !Asset->GetPlacementOffset(AssetOffset, Error) || Data.Cells.Num() != Read.Cells.Num())
		return TEXT("Error: ") + (Error.IsEmpty() ? TEXT("Prefab capture did not preserve the cell count.") : Error);
	const FIntVector Center = Read.Cells[0].Position - Data.Cells[0].Offset;
	auto Rebase = [&](FIntVector& Position) -> bool
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int64 Value = int64(Position[Axis]) + Center[Axis] - Origin[Axis] - AssetOffset[Axis];
			if (Value < -int64(VoxelBlock::MaxAbsCoordinate) || Value >= VoxelBlock::MaxAbsCoordinate) return false;
			Position[Axis] = static_cast<int32>(Value);
		}
		return true;
	};
	for (FVoxelPrefabCell& Cell : Data.Cells) if (!Rebase(Cell.Offset)) return TEXT("Error: rebased cell is out of bounds.");
	for (FVoxelPrefabObject& Object : Data.Objects) if (!Rebase(Object.Offset)) return TEXT("Error: rebased object is out of bounds.");
	FVoxelPrefabSaveData Original;
	if (!Asset->DecodeCells(Original, Error)) return TEXT("Error: ") + Error;
	TSet<FIntVector> CapturedPositions;
	for (const FVoxelPrefabCell& Cell : Data.Cells) CapturedPositions.Add(Cell.Offset);
	for (const FVoxelPrefabCell& OriginalCell : Original.Cells)
	{
		if (CapturedPositions.Contains(OriginalCell.Offset)) continue;
		FIntVector WorldPosition;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int64 Value = int64(OriginalCell.Offset[Axis]) + AssetOffset[Axis] + Origin[Axis];
			if (Value < -int64(VoxelBlock::MaxAbsCoordinate) || Value >= VoxelBlock::MaxAbsCoordinate)
				return TEXT("Error: original prefab cell is out of scene bounds.");
			WorldPosition[Axis] = static_cast<int32>(Value);
		}
		FVoxelBlockState State;
		if (WorldPosition.Z < 0 || !Voxel->GetRuntime()->TryGetBlock(WorldPosition, State))
			return TEXT("Error: an original prefab cell is not loaded in the scene.");
		FVoxelPrefabCell Cell;
		Cell.Offset = OriginalCell.Offset;
		Cell.bClear = State.IsAir();
		if (!Cell.bClear && !FVoxelItemBridge::ToItem(*Read.Registry, State, 1, Cell.Item))
			return TEXT("Error: an original prefab cell could not be converted.");
		Data.Cells.Add(MoveTemp(Cell));
	}
	if (Data.Objects.Num() < Original.Objects.Num())
		return TEXT("Error: scene capture omitted original prefab objects.");
	if (!IsCurrent(Read)) return TEXT("Error: the scene changed during prefab capture.");
	if (!UVoxelPrefabData::ValidateCells(Data, *Read.Registry, Error)) return TEXT("Error: ") + Error;
	if (bApply)
	{
		const FScopedTransaction Transaction(NSLOCTEXT("VoxelSceneEditor", "UpdatePrefab", "Update voxel prefab from scene"));
		Asset->Modify();
		if (!Asset->SetPackedData(Data, Error)) return TEXT("Error: ") + Error;
		Asset->PostEditChange();
		Asset->MarkPackageDirty();
	}
	return FString::Printf(TEXT("%s prefab: %d cells, %d objects. Save the asset explicitly."), bApply ? TEXT("Updated") : TEXT("Validated"), Data.Cells.Num(), Data.Objects.Num());
}

bool UVoxelSceneEditorToolset::CloseSceneRead(const FString& ReadId)
{
	using namespace VoxelSceneEditorToolset;
	FGuid Id;
	if (!IsInGameThread() || !FGuid::Parse(ReadId, Id)) return false;
	const TSharedPtr<FRead>* Found = Reads.Find(Id);
	if (!Found) return false;
	if ((*Found)->Job) (*Found)->Job->Cancel();
	Reads.Remove(Id);
	return true;
}

void UVoxelSceneEditorToolset::CloseAllSceneReads()
{
	using namespace VoxelSceneEditorToolset;
	for (const TPair<FGuid, TSharedPtr<FRead>>& Pair : Reads)
	{
		if (Pair.Value->Job) Pair.Value->Job->Cancel();
	}
	Reads.Reset();
}
