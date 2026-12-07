#include "Voxel/Interaction/VoxelSceneEditing.h"

#include "Ability/Inventory/InventoryModule.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Interaction/VoxelEditTransaction.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/VoxelModule.h"

TArray<uint16> FVoxelSceneEditing::GetValidStateExamples(const FVoxelRegistrySnapshot& InRegistry, const FVoxelRuntimeDefinition& InDefinition)
{
	constexpr int32 MaxExamples = 16;
	TArray<uint16> Examples;
	for (uint32 State = 0; State <= MAX_uint16 && Examples.Num() < MaxExamples; ++State)
	{
		if (InRegistry.IsValid({InDefinition.TypeId, static_cast<uint16>(State)})) Examples.Add(static_cast<uint16>(State));
	}
	return Examples;
}

bool FVoxelSceneEditing::BuildSchema(const TArray<FPrimaryAssetId>& InAllowedTypes, FString& OutJson, bool bIncludeObjects)
{
	auto Scalar = [](const TCHAR* InType)
	{
		const TSharedRef<FJsonObject> Field = MakeShared<FJsonObject>();
		Field->SetStringField(TEXT("type"), InType);
		return Field;
	};
	TArray<TSharedPtr<FJsonValue>> TypeNames;
	for (const FPrimaryAssetId& Id : InAllowedTypes) TypeNames.Add(MakeShared<FJsonValueString>(Id.ToString()));
	TypeNames.Add(MakeShared<FJsonValueString>(TEXT("air")));
	const TSharedRef<FJsonObject> Type = Scalar(TEXT("string"));
	Type->SetArrayField(TEXT("enum"), TypeNames);
	const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
	Properties->SetObjectField(TEXT("X"), Scalar(TEXT("integer")));
	Properties->SetObjectField(TEXT("Y"), Scalar(TEXT("integer")));
	Properties->SetObjectField(TEXT("Z"), Scalar(TEXT("integer")));
	Properties->SetObjectField(TEXT("Type"), Type);
	Properties->SetObjectField(TEXT("State"), Scalar(TEXT("integer")));
	const TSharedRef<FJsonObject> Cell = Scalar(TEXT("object"));
	Cell->SetObjectField(TEXT("properties"), Properties);
	Cell->SetArrayField(TEXT("required"), {MakeShared<FJsonValueString>(TEXT("X")), MakeShared<FJsonValueString>(TEXT("Y")), MakeShared<FJsonValueString>(TEXT("Z")), MakeShared<FJsonValueString>(TEXT("Type")), MakeShared<FJsonValueString>(TEXT("State"))});
	Cell->SetBoolField(TEXT("additionalProperties"), false);
	const TSharedRef<FJsonObject> Cells = Scalar(TEXT("array"));
	Cells->SetObjectField(TEXT("items"), Cell);
	Cells->SetStringField(TEXT("description"), TEXT("Include only the changed cells, up to MaxCells."));
	const TSharedRef<FJsonObject> RootProperties = MakeShared<FJsonObject>();
	RootProperties->SetObjectField(TEXT("Summary"), Scalar(TEXT("string")));
	RootProperties->SetObjectField(TEXT("Cells"), Cells);
	const TSharedRef<FJsonObject> Schema = Scalar(TEXT("object"));
	Schema->SetObjectField(TEXT("properties"), RootProperties);
	TArray<TSharedPtr<FJsonValue>> Required{MakeShared<FJsonValueString>(TEXT("Summary")), MakeShared<FJsonValueString>(TEXT("Cells"))};
	if (bIncludeObjects)
	{
		const TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> ObjectRequired;
		for (const TCHAR* Field : {TEXT("Action"), TEXT("Id"), TEXT("Type")})
		{
			Fields->SetObjectField(Field, Scalar(TEXT("string")));
			ObjectRequired.Add(MakeShared<FJsonValueString>(Field));
		}
		for (const TCHAR* Field : {TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("Yaw")})
		{
			Fields->SetObjectField(Field, Scalar(TEXT("integer")));
			ObjectRequired.Add(MakeShared<FJsonValueString>(Field));
		}
		const TSharedRef<FJsonObject> Item = Scalar(TEXT("object"));
		Item->SetObjectField(TEXT("properties"), Fields);
		Item->SetArrayField(TEXT("required"), ObjectRequired);
		Item->SetBoolField(TEXT("additionalProperties"), false);
		const TSharedRef<FJsonObject> Objects = Scalar(TEXT("array"));
		Objects->SetObjectField(TEXT("items"), Item);
		RootProperties->SetObjectField(TEXT("Objects"), Objects);
		Required.Add(MakeShared<FJsonValueString>(TEXT("Objects")));
	}
	Schema->SetArrayField(TEXT("required"), Required);
	Schema->SetBoolField(TEXT("additionalProperties"), false);
	OutJson.Reset();
	return FJsonSerializer::Serialize(Schema, TJsonWriterFactory<>::Create(&OutJson));
}

bool FVoxelSceneEditing::MakeSnapshot(const FIntVector& InOrigin, const FVoxelRegistrySnapshot& InRegistry, const FVoxelOverlaySnapshotSet& InSnapshot, const TArray<FVoxelCellEdit>& InCells, FVoxelSceneSnapshot& OutSnapshot, FString& OutError, const TAtomic<bool>* InCancelled)
{
	FVoxelSceneSnapshot Result;
	TArray<TSharedPtr<FJsonValue>> Cells;
	for (const FVoxelCellEdit& Edit : InCells)
	{
		if (InCancelled && InCancelled->Load())
		{
			OutError = TEXT("Scene context preparation cancelled.");
			return false;
		}
		if (Edit.Position.Z < 0) continue;
		const FIntVector Local = Edit.Position - InOrigin;
		Result.ObservedCells.Add(Edit.Position, Edit.Value);
		const FVoxelRuntimeDefinition* Definition = InRegistry.Find(Edit.Value.TypeId);
		const FVoxelSectionKey Key = VoxelCoord::Section(Edit.Position);
		const FVoxelOverlaySnapshot* Overlay = InSnapshot.Find(FIntVector(Key.X, Key.Y, Key.Z));
		const bool bProtected = (Overlay && Overlay->Entities.Contains(VoxelCoord::Linear(VoxelCoord::Local(Edit.Position)))) ||
			(!Edit.Value.IsAir() && (!Definition || !Definition->AssetID.IsValid() || Definition->EntityKind != 0));
		const FString Type = Edit.Value.IsAir() ? TEXT("air") : Definition && Definition->AssetID.IsValid() ? Definition->AssetID.ToString() : TEXT("unregistered");
		Cells.Add(MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{
			MakeShared<FJsonValueNumber>(Local.X), MakeShared<FJsonValueNumber>(Local.Y), MakeShared<FJsonValueNumber>(Local.Z),
			MakeShared<FJsonValueString>(Type), MakeShared<FJsonValueNumber>(Edit.Value.State), MakeShared<FJsonValueBoolean>(bProtected)}));
	}
	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("Encoding"), TEXT("All committed superflat edits at absolute world Z >= 0 are listed as [local X, local Y, local Z, existing type, state, protected]. Local coordinates are relative to Origin and may be negative even when world Z is nonnegative. Air denotes a removed block. Unlisted cells are unknown, not necessarily air. Protected cells and absolute world Z < 0 cannot be edited."));
	Json->SetArrayField(TEXT("Cells"), Cells);
	if (!FJsonSerializer::Serialize(Json, TJsonWriterFactory<>::Create(&Result.Json)))
	{
		OutError = TEXT("Could not serialize the modified block context.");
		return false;
	}
	OutSnapshot = MoveTemp(Result);
	OutError.Reset();
	return true;
}

bool FVoxelSceneEditing::ValidateCandidate(const FVoxelRegistrySnapshot& InRegistry, const FVoxelWorldRuntime& InWorld, const FVoxelShapeRegistry& InShapes, const TArray<FVoxelCellEdit>& InCells, FString& OutError)
{
	if (!ValidatePlainBlocks(InRegistry, InWorld, InCells, OutError)) return false;
	TArray<FVoxelCellEdit> Rechecked = InCells;
	if (!FVoxelEditTransaction::ValidateBatch(InWorld, InRegistry, InShapes, Rechecked, OutError)) return false;
	TMap<FIntVector, FVoxelCellEdit> Original;
	for (const FVoxelCellEdit& Edit : InCells) Original.Add(Edit.Position, Edit);
	if (Original.Num() != InCells.Num() || Rechecked.Num() != InCells.Num())
	{
		OutError = TEXT("Neighboring blocks changed the proposed edit; regenerate the candidate.");
		return false;
	}
	for (const FVoxelCellEdit& Edit : Rechecked)
	{
		const FVoxelCellEdit* Previous = Original.Find(Edit.Position);
		if (!Previous || Previous->Expected != Edit.Expected || Previous->Value != Edit.Value)
		{
			OutError = TEXT("Neighboring blocks changed the proposed edit; regenerate the candidate.");
			return false;
		}
	}
	return true;
}

bool FVoxelSceneEditing::ValidatePlainBlocks(const FVoxelRegistrySnapshot& InRegistry, const FVoxelWorldRuntime& InWorld, const TArray<FVoxelCellEdit>& InCells, FString& OutError)
{
	for (const FVoxelCellEdit& Edit : InCells)
	{
		FVoxelBlockState Current;
		if (!InWorld.TryGetBlock(Edit.Position, Current) || Current != Edit.Expected)
		{
			OutError = TEXT("The scene changed after the candidate was prepared.");
			return false;
		}
		const FVoxelRuntimeDefinition* Before = Current.IsAir() ? nullptr : InRegistry.Find(Current.TypeId);
		const FVoxelRuntimeDefinition* After = Edit.Value.IsAir() ? nullptr : InRegistry.Find(Edit.Value.TypeId);
		if ((!Current.IsAir() && !Before) || (!Edit.Value.IsAir() && !After) ||
			(Before && (!Before->AssetID.IsValid() || Before->EntityKind != 0)) ||
			(After && (!After->AssetID.IsValid() || After->EntityKind != 0)) ||
			InWorld.FindEntity(Edit.Position))
		{
			OutError = TEXT("Scene block generation cannot replace or create block entities.");
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FVoxelSceneEditing::Submit(UVoxelModule& InVoxel, UInventoryModule& InInventory, const FVoxelSceneEditVersion& InVersion, const TArray<FVoxelCellEdit>& InCells, FInventoryCommandResult& OutResult, FString& OutError)
{
	OutResult = FInventoryCommandResult();
	const UWorld* World = InVoxel.GetWorld();
	const auto Registry = InVoxel.GetRegistry();
	const auto Shapes = InVoxel.GetShapes();
	if (!World || World != InInventory.GetWorld() || World->GetNetMode() != NM_Standalone || !InVoxel.IsAuthority() || !InVoxel.IsReady() ||
		!InVoxel.GetRuntime() || !Registry || !Shapes || InCells.IsEmpty() || InCells.Num() > 4096 ||
		!InVersion.InventoryWorldEpoch.IsValid() || InVersion.InventoryWorldEpoch != InInventory.GetWorldEpoch() ||
		InVersion.VoxelWorldEpoch != InVoxel.GetWorldEpoch() || InVersion.RegistryHash != Registry->Hash)
	{
		OutError = TEXT("The voxel scene is unavailable, unauthorized, or the edit exceeds its limits.");
		return false;
	}
	for (const FVoxelCellEdit& Cell : InCells)
	{
		if (Cell.Position.Z < 0)
		{
			OutError = TEXT("Scene edits cannot modify cells below Z 0.");
			return false;
		}
	}
	if (!ValidateCandidate(*Registry, *InVoxel.GetRuntime(), *Shapes, InCells, OutError)) return false;
	FVoxelInteractionPlan Plan;
	Plan.Cells = InCells;
	Plan.EventId = FGuid::NewGuid();
	Plan.ObjectAction = TEXT("Scene.GenerateBlocks");
	FInventoryBatchRequest Batch;
	return InVoxel.ExecuteInventoryWorldEdit(Plan, nullptr, Batch, InInventory.MakeServerAuthority(InInventory.GetWorldId(), TEXT("Scene.GenerateBlocks")), OutResult, OutError);
}

namespace VoxelSceneEditingPrivate
{
	bool ReadInteger(const FJsonObject& InObject, const TCHAR* InName, int32& OutValue)
	{
		double Number = 0;
		if (!InObject.TryGetNumberField(InName, Number) || !FMath::IsFinite(Number) || Number < MIN_int32 || Number > MAX_int32 || FMath::TruncToDouble(Number) != Number) return false;
		OutValue = static_cast<int32>(Number);
		return true;
	}
}

bool FVoxelSceneEditing::ValidateContext(const FVoxelSceneEditContext& InContext, const FVoxelRegistrySnapshot& InRegistry, TMap<FString, uint16>& OutTypes, FString& OutError)
{
	OutTypes.Reset();
	if (InContext.MaxCells < 1 || InContext.MaxCells > 4096 || InContext.AllowedTypes.Num() > 256 ||
		!VoxelCoord::IsValid(InContext.Origin) || InContext.Min.X >= InContext.Max.X || InContext.Min.Y >= InContext.Max.Y || InContext.Min.Z >= InContext.Max.Z)
	{
		OutError = TEXT("The scene generation bounds, cell limit, origin or allowed types are invalid.");
		return false;
	}
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const int64 Min = static_cast<int64>(InContext.Origin[Axis]) + InContext.Min[Axis];
		const int64 Max = static_cast<int64>(InContext.Origin[Axis]) + InContext.Max[Axis] - 1;
		if (Min < -static_cast<int64>(VoxelBlock::MaxAbsCoordinate) || Max >= VoxelBlock::MaxAbsCoordinate)
		{
			OutError = TEXT("The scene generation bounds exceed world coordinates.");
			return false;
		}
	}
	for (const FPrimaryAssetId& Id : InContext.AllowedTypes)
	{
		const FVoxelRuntimeDefinition* Definition = InRegistry.Find(Id);
		if (!Id.IsValid() || !Definition || Definition->TypeId == VoxelBlock::Air ||
			Definition->EntityKind != 0 || OutTypes.Contains(Id.ToString()))
		{
			OutError = TEXT("Allowed scene generation types must be distinct registered blocks without block entities.");
			return false;
		}
		OutTypes.Add(Id.ToString(), Definition->TypeId);
	}
	return true;
}

bool FVoxelSceneEditing::BuildPlan(const FVoxelSceneEditContext& InContext, const FVoxelRegistrySnapshot& InRegistry, const FVoxelWorldRuntime& InWorld, const FVoxelShapeRegistry& InShapes, const FString& InArguments, TArray<FVoxelCellEdit>& OutCells, FString& OutSummary, FString& OutError)
{
	TMap<FString, uint16> Types;
	if (!FVoxelSceneEditing::ValidateContext(InContext, InRegistry, Types, OutError)) return false;
	TSharedPtr<FJsonObject> Root;
	const TArray<TSharedPtr<FJsonValue>>* Cells = nullptr;
	const bool bIncludeObjects = !InContext.ObjectContextJson.IsEmpty();
	FString Summary;
	if (InArguments.Len() > (4 * 1024 * 1024) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InArguments), Root) || !Root.IsValid() ||
		Root->Values.Num() != (bIncludeObjects ? 3 : 2) || !Root->TryGetStringField(TEXT("Summary"), Summary) || Summary.Len() > 4096 ||
		!Root->TryGetArrayField(TEXT("Cells"), Cells) || (!bIncludeObjects && Cells->IsEmpty()) || Cells->Num() > InContext.MaxCells)
	{
		OutError = TEXT("The scene proposal is malformed, empty or exceeds its limits.");
		return false;
	}
	if (Cells->IsEmpty())
	{
		OutCells.Reset();
		OutSummary = MoveTemp(Summary);
		OutError.Reset();
		return true;
	}
	TSet<FIntVector> Seen;
	TArray<FVoxelCellEdit> Candidate;
	Candidate.Reserve(Cells->Num());
	auto IsObservedCurrent = [&InContext, &InWorld](const FVoxelCellEdit& InEdit)
	{
		const FVoxelBlockState* Observed = InContext.ObservedCells.Find(InEdit.Position);
		const FVoxelSectionKey Section = VoxelCoord::Section(InEdit.Position);
		const TSharedPtr<const FVoxelOverlaySnapshot, ESPMode::ThreadSafe> Overlay = InWorld.FindCommittedOverlay(FIntVector(Section.X, Section.Y, Section.Z));
		const FVoxelBlockState* Modified = Overlay ? Overlay->Blocks.Find(VoxelCoord::Linear(VoxelCoord::Local(InEdit.Position))) : nullptr;
		return Observed ? Modified && *Observed == *Modified && *Observed == InEdit.Expected : !Modified;
	};
	for (const TSharedPtr<FJsonValue>& Value : *Cells)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		FIntVector Local;
		int32 State = 0;
		FString Type;
		if (!Value.IsValid() || !Value->TryGetObject(Object) || !Object || !Object->IsValid() || (*Object)->Values.Num() != 5 ||
			!VoxelSceneEditingPrivate::ReadInteger(**Object, TEXT("X"), Local.X) || !VoxelSceneEditingPrivate::ReadInteger(**Object, TEXT("Y"), Local.Y) || !VoxelSceneEditingPrivate::ReadInteger(**Object, TEXT("Z"), Local.Z) ||
			!VoxelSceneEditingPrivate::ReadInteger(**Object, TEXT("State"), State) || State < 0 || State > MAX_uint16 || !(*Object)->TryGetStringField(TEXT("Type"), Type) ||
			Local.X < InContext.Min.X || Local.Y < InContext.Min.Y || Local.Z < InContext.Min.Z || Local.X >= InContext.Max.X || Local.Y >= InContext.Max.Y || Local.Z >= InContext.Max.Z)
		{
			OutError = TEXT("A proposed scene block has invalid fields or lies outside the requested bounds.");
			return false;
		}
		const uint16* TypeId = Types.Find(Type);
		const bool bAir = Type == TEXT("air");
		const FIntVector Position = InContext.Origin + Local;
		if (InContext.bHasWorldContext && Position.Z < 0)
		{
			OutError = TEXT("Scene generation cannot modify cells below Z 0.");
			return false;
		}
		const FVoxelBlockState NewState{TypeId ? *TypeId : uint16(0), static_cast<uint16>(State)};
		FVoxelCellEdit Edit;
		Edit.Position = Position;
		Edit.Value = NewState;
		if ((!TypeId && !bAir) || Seen.Contains(Position) || !InRegistry.IsValid(NewState) || !InWorld.TryGetBlock(Position, Edit.Expected))
		{
			OutError = TEXT("A proposed block is duplicated, unregistered, has an invalid state, or is not loaded.");
			return false;
		}
		if (InContext.bHasWorldContext)
		{
			if (!IsObservedCurrent(Edit))
			{
				OutError = TEXT("A proposed block changed after context capture; generate again.");
				return false;
			}
		}
		Seen.Add(Position);
		Candidate.Add(Edit);
	}
	if (!FVoxelEditTransaction::ValidateBatch(InWorld, InRegistry, InShapes, Candidate, OutError)) return false;
	if (!FVoxelSceneEditing::ValidatePlainBlocks(InRegistry, InWorld, Candidate, OutError)) return false;
	for (const FVoxelCellEdit& Edit : Candidate)
	{
		const FIntVector Local = Edit.Position - InContext.Origin;
		if (Local.X < InContext.Min.X || Local.Y < InContext.Min.Y || Local.Z < InContext.Min.Z ||
			Local.X >= InContext.Max.X || Local.Y >= InContext.Max.Y || Local.Z >= InContext.Max.Z)
		{
			OutError = TEXT("A dependent block update would exceed the requested edit bounds.");
			return false;
		}
		if (InContext.bHasWorldContext && Edit.Position.Z < 0)
		{
			OutError = TEXT("A dependent block update would modify the excluded foundation layer.");
			return false;
		}
		if (InContext.bHasWorldContext && InContext.bObservedCellsComplete && !Seen.Contains(Edit.Position))
		{
			if (!IsObservedCurrent(Edit))
			{
				OutError = TEXT("A dependent block changed after context capture; generate again.");
				return false;
			}
		}
		if (InWorld.FindEntity(Edit.Position))
		{
			OutError = TEXT("Scene block generation cannot replace or create scene objects or block entities.");
			return false;
		}
	}
	if ((!bIncludeObjects && Candidate.IsEmpty()) || Candidate.Num() > InContext.MaxCells)
	{
		OutError = TEXT("The validated scene edit is empty or exceeds the cell limit.");
		return false;
	}
	OutCells = MoveTemp(Candidate);
	OutSummary = MoveTemp(Summary);
	OutError.Reset();
	return true;
}
