#include "AI/Voxel/VoxelSceneAIContract.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"
#include "Voxel/Runtime/VoxelRegistry.h"

namespace VoxelSceneAI
{
	TSharedRef<FJsonObject> Vector(const FIntVector& InValue)
	{
		const TSharedRef<FJsonObject> Value = MakeShared<FJsonObject>();
		Value->SetNumberField(TEXT("X"), InValue.X);
		Value->SetNumberField(TEXT("Y"), InValue.Y);
		Value->SetNumberField(TEXT("Z"), InValue.Z);
		return Value;
	}
}

bool FVoxelSceneAIContract::CaptureWorldContext(FVoxelSceneEditContext& InOutContext, const FVoxelRegistrySnapshot& InRegistry, const FVoxelOverlaySnapshotSet& InSnapshot, const TArray<FVoxelCellEdit>& InCells, FString& OutError, const TAtomic<bool>* InCancelled)
{
	InOutContext.ObservedCells.Reset();
	InOutContext.WorldContextJson.Reset();
	InOutContext.bHasWorldContext = false;
	InOutContext.bObservedCellsComplete = false;
	FVoxelSceneSnapshot Snapshot;
	if (!FVoxelSceneEditing::MakeSnapshot(InOutContext.Origin, 
		InRegistry, InSnapshot, InCells, Snapshot, OutError, InCancelled)) return false;
	TMap<FString, uint16> Types;
	if (!FVoxelSceneEditing::ValidateContext(InOutContext, InRegistry, Types, OutError)) return false;
	InOutContext.WorldContextJson = MoveTemp(Snapshot.Json);
	InOutContext.ObservedCells = MoveTemp(Snapshot.ObservedCells);
	InOutContext.bHasWorldContext = true;
	InOutContext.bObservedCellsComplete = true;
	OutError.Reset();
	return true;
}

bool FVoxelSceneAIContract::BuildInput(const FVoxelSceneEditContext& InContext, const FVoxelRegistrySnapshot& InRegistry, const FString& InPrompt, FAIRequestInput& OutInput, FString& OutError)
{
	TMap<FString, uint16> Types;
	if (!FVoxelSceneEditing::ValidateContext(InContext, InRegistry, Types, OutError)) return false;
	if (InPrompt.TrimStartAndEnd().IsEmpty() || InPrompt.Len() > 16384)
	{
		OutError = TEXT("A scene description of at most 16384 characters is required.");
		return false;
	}
	TArray<TSharedPtr<FJsonValue>> TypeNames;
	const TSharedRef<FJsonObject> DefaultStateValidity = MakeShared<FJsonObject>();
	const TSharedRef<FJsonObject> ValidStates = MakeShared<FJsonObject>();
	const TSharedRef<FJsonObject> TypeDetails = MakeShared<FJsonObject>();
	TMap<EVoxelShapeKind, TArray<uint16>> SharedShapeStates;
	for (const FPrimaryAssetId& Id : InContext.AllowedTypes)
	{
		const FString Name = Id.ToString();
		TypeNames.Add(MakeShared<FJsonValueString>(Name));
		DefaultStateValidity->SetBoolField(Name, InRegistry.IsValid(FVoxelBlockState{Types.FindChecked(Name), 0}));
		const FVoxelRuntimeDefinition* Definition = InRegistry.Find(Types.FindChecked(Name));
		const TSharedRef<FJsonObject> Detail = MakeShared<FJsonObject>();
		Detail->SetStringField(TEXT("BlockName"), Definition->BlockName.ToString());
		Detail->SetStringField(TEXT("Shape"), StaticEnum<EVoxelShapeKind>()->GetNameStringByValue(static_cast<int64>(Definition->Shape)));
		Detail->SetBoolField(TEXT("Solid"), Definition->bSolid);
		Detail->SetBoolField(TEXT("Replaceable"), Definition->bReplaceable);
		switch (Definition->Shape)
		{
		case EVoxelShapeKind::Slab:
			Detail->SetStringField(TEXT("PlacementRules"), TEXT("Bit 8 selects the upper half; bit 2048 selects a double slab and cannot be combined with bit 8."));
			break;
		case EVoxelShapeKind::Pane:
			Detail->SetStringField(TEXT("PlacementRules"), TEXT("Horizontal connections are recalculated from neighboring blocks during validation."));
			break;
		default:
			break;
		}
		if (Definition->bRequiresFloorSupport)
			Detail->SetStringField(TEXT("SupportRules"), TEXT("Requires a full solid supporting face immediately below."));
		TypeDetails->SetObjectField(Name, Detail);
		TArray<uint16> Examples;
		if (const TArray<uint16>* Cached = SharedShapeStates.Find(Definition->Shape))
		{
			Examples = *Cached;
		}
		else
		{
			Examples = FVoxelSceneEditing::GetValidStateExamples(InRegistry, *Definition);
			SharedShapeStates.Add(Definition->Shape, Examples);
		}
		if (Examples.IsEmpty())
		{
			OutError = TEXT("A selected block type has no available valid state: ") + Name;
			return false;
		}
		TArray<TSharedPtr<FJsonValue>> StateValues;
		for (const uint16 State : Examples) StateValues.Add(MakeShared<FJsonValueNumber>(State));
		ValidStates->SetArrayField(Name, StateValues);
	}
	TypeNames.Add(MakeShared<FJsonValueString>(TEXT("air")));
	DefaultStateValidity->SetBoolField(TEXT("air"), true);
	ValidStates->SetArrayField(TEXT("air"), {MakeShared<FJsonValueNumber>(0)});
	const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
	Context->SetObjectField(TEXT("Origin"), VoxelSceneAI::Vector(InContext.Origin));
	Context->SetObjectField(TEXT("MinInclusive"), VoxelSceneAI::Vector(InContext.Min));
	Context->SetObjectField(TEXT("MaxExclusive"), VoxelSceneAI::Vector(InContext.Max));
	Context->SetNumberField(TEXT("MaxCells"), InContext.MaxCells);
	Context->SetArrayField(TEXT("AllowedTypes"), TypeNames);
	Context->SetObjectField(TEXT("DefaultStateValidity"), DefaultStateValidity);
	Context->SetObjectField(TEXT("ValidStateExamples"), ValidStates);
	Context->SetObjectField(TEXT("TypeDetails"), TypeDetails);

	FAIRequestInput Input;
	Input.FunctionName = TEXT("propose_scene_blocks");
	Input.FunctionDescription = TEXT("Propose a reviewable set of blocks in a bounded local coordinate region.");
	Input.Instructions = TEXT("Return one proposal using the supplied function. Coordinates are integer offsets relative to Origin, bounded by MinInclusive and MaxExclusive. ExistingBlocks includes committed edits outside those bounds for context; do not edit outside the bounds. Emit only cells to change, and never modify protected or unloaded cells. Use type 'air' with state 0 to remove an ordinary block. Otherwise use only AllowedTypes and consult TypeDetails for each block's shape and properties. Never repeat a coordinate, and return at least 1 cell and at most MaxCells cells. Summary must contain at most 4096 UTF-16 code units. State must be an integer from 0 through 65535 inclusive. For each type use only its values in ValidStateExamples; this list contains valid examples and may not include every valid state. Use State 0 by default only when DefaultStateValidity for that type is true. The proposal does not directly edit the world.");
	Input.Prompt = InPrompt;
	if (!FJsonSerializer::Serialize(Context, TJsonWriterFactory<>::Create(&Input.ContextJson)) || !FVoxelSceneEditing::BuildSchema(InContext.AllowedTypes, Input.ParametersSchemaJson))
	{
		OutError = TEXT("Could not serialize the scene generation contract.");
		return false;
	}
	if (InContext.bHasWorldContext)
	{
		Input.ContextJson.TrimEndInline();
		if (Input.ContextJson.IsEmpty() || !Input.ContextJson.EndsWith(TEXT("}")) || InContext.WorldContextJson.IsEmpty())
		{
			OutError = TEXT("The modified block context is incomplete.");
			return false;
		}
		Input.ContextJson.LeftChopInline(1);
		Input.ContextJson += TEXT(",\"ExistingBlocks\":") + InContext.WorldContextJson + TEXT("}");
	}
	OutInput = MoveTemp(Input);
	OutError.Reset();
	return true;
}

