#include "AI/Voxel/VoxelSceneAIContract.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/AssetManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Generation/VoxelGenerationTypes.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Voxels/Data/VoxelData.h"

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

	TArray<TSharedPtr<FJsonValue>> Coordinates(const FVector& InValue)
	{
		return {MakeShared<FJsonValueNumber>(InValue.X), MakeShared<FJsonValueNumber>(InValue.Y), MakeShared<FJsonValueNumber>(InValue.Z)};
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
		if (const UVoxelData* Source = Cast<UVoxelData>(UAssetManager::Get().GetPrimaryAssetObject(Id)))
		{
			Detail->SetStringField(TEXT("Name"), Source->Name.ToString());
			Detail->SetStringField(TEXT("Description"), Source->Detail.ToString());
			TArray<TSharedPtr<FJsonValue>> Textures;
			for (uint8 Face = 0; Face < 6; ++Face)
			{
				Textures.Add(MakeShared<FJsonValueString>(Source->FaceMaterials.Get(Face).Texture.ToSoftObjectPath().GetAssetName()));
			}
			Detail->SetArrayField(TEXT("FaceTextures"), Textures);
		}
		Detail->SetStringField(TEXT("Shape"), StaticEnum<EVoxelShapeKind>()->GetNameStringByValue(static_cast<int64>(Definition->Shape)));
		Detail->SetObjectField(TEXT("GridCells"), VoxelSceneAI::Vector(FIntVector(1)));
		Detail->SetStringField(TEXT("RenderGroup"), StaticEnum<EVoxelRenderGroup>()->GetNameStringByValue(static_cast<int64>(Definition->RenderGroup)));
		TArray<TSharedPtr<FJsonValue>> FaceTints;
		for (const FVoxelRuntimeFaceRef& Face : Definition->Faces)
		{
			FaceTints.Add(MakeShared<FJsonValueString>(Face.Tint.ToFColorSRGB().ToHex()));
		}
		Detail->SetArrayField(TEXT("FaceTints"), FaceTints);
		if (Definition->ModelBoundsCm.IsValid)
		{
			Detail->SetArrayField(TEXT("VisualBoundsMinCm"), VoxelSceneAI::Coordinates(Definition->ModelBoundsCm.Min));
			Detail->SetArrayField(TEXT("VisualBoundsMaxCm"), VoxelSceneAI::Coordinates(Definition->ModelBoundsCm.Max));
			Detail->SetArrayField(TEXT("VisualOffsetCm"), VoxelSceneAI::Coordinates(Definition->ModelOffsetCm));
			if (InContext.BlockSizeCm > 0.0)
			{
				Detail->SetArrayField(TEXT("VisualSpanInCells"), VoxelSceneAI::Coordinates(Definition->ModelBoundsCm.GetSize() / InContext.BlockSizeCm));
			}
		}
		if (Definition->WorldRenderMesh.IsValid()) Detail->SetStringField(TEXT("VisualMesh"), Definition->WorldRenderMesh.GetAssetName());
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
	if (InContext.BlockSizeCm > 0.0) Context->SetNumberField(TEXT("BlockSizeCm"), InContext.BlockSizeCm);
	if (InContext.bHasWorldContext)
	{
		const int32 GroundTopZ = VoxelGeneration::SuperflatSurfaceZ + 1;
		Context->SetNumberField(TEXT("GroundTopZWorld"), GroundTopZ);
		Context->SetNumberField(TEXT("GroundTopZLocal"), GroundTopZ - InContext.Origin.Z);
	}
	const bool bIncludeObjects = !InContext.ObjectContextJson.IsEmpty();
	if (bIncludeObjects)
	{
		TSharedPtr<FJsonObject> Objects;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InContext.ObjectContextJson), Objects) || !Objects)
		{
			OutError = TEXT("The scene object context is invalid.");
			return false;
		}
		Context->SetObjectField(TEXT("SceneObjects"), Objects);
	}

	FAIRequestInput Input;
	Input.FunctionName = TEXT("propose_scene_blocks");
	Input.FunctionDescription = TEXT("Propose a reviewable set of blocks in a bounded local coordinate region.");
	Input.Instructions = TEXT("Return one proposal using the supplied function. Coordinates are integer offsets relative to Origin, bounded by MinInclusive and MaxExclusive. ExistingBlocks includes committed edits outside those bounds for context; do not edit outside the bounds. Emit only cells to change, and never modify protected or unloaded cells. Use type 'air' with state 0 to remove an ordinary block. Otherwise use only AllowedTypes and consult TypeDetails for each block's shape and properties. Never repeat a coordinate, and return at least 1 cell and at most MaxCells cells. Summary must contain at most 4096 UTF-16 code units. State must be an integer from 0 through 65535 inclusive. For each type use only its values in ValidStateExamples; this list contains valid examples and may not include every valid state. Use State 0 by default only when DefaultStateValidity for that type is true. The proposal does not directly edit the world.");
	if (bIncludeObjects)
	{
		Input.FunctionName = TEXT("propose_prefab_changes");
		Input.FunctionDescription = TEXT("Propose a reviewable set of edits to voxel blocks and placed scene objects.");
		Input.Instructions.ReplaceInline(TEXT("return at least 1 cell and at most MaxCells cells"), TEXT("return at most MaxCells cells"));
		Input.Instructions += TEXT(" Use any attached reference images as visual design guidance. Preserve existing cells and instances unless the request requires changing them. Ordinary blocks are stored at a single grid coordinate; a custom block's visual bounds can extend into adjacent cells. Multi-cell objects must use SceneObjects instead of being approximated by ordinary blocks. Each object footprint entry is [local X, local Y, local Z, needs floor], relative to the object anchor at yaw 0. Yaw is a quarter-turn from 0 to 3 about +Z (1 turns +X towards +Y); rotate the whole footprint and support direction. For Place use the exact catalog Type, an empty Id, the new anchor and yaw. For Move (including rotation in place) use the existing editable Id and its original Type with the new anchor and yaw. For Remove use the existing editable Id, Type, anchor and yaw. Return both arrays, using an empty array when there is nothing to change in that category. Include at least one change overall and respect MaxObjectEdits.");
	}
	Input.Prompt = InPrompt;
	if (InContext.bHasWorldContext)
	{
		Input.Instructions += TEXT(" The prefab world is superflat. GroundTopZLocal is the plane on which ground-level object anchors stand, not the player's view height. ExistingBlocks lists committed edits over that baseline; an empty list still has solid natural ground below that plane. For a new standalone structure, center the main footprint on Origin in X and Y and put ground-level elements on GroundTopZLocal. Keep surrounding elements near the footprint. For edits to existing structures, use their recorded coordinates and move only what the request calls for.");
	}
	if (bIncludeObjects)
	{
		Input.Instructions += TEXT(" PlacementCollisionBoundsCm is the closed/default collision envelope at yaw 0. PlacementCollisionBoxesCm, when present, describes its separate parts. X and Y are relative to the center of the anchor cell. For floor-anchored objects Z=0 is the lowest collision face, which the engine places exactly on the anchor plane. Use the collision data to find clearance and support heights; do not add a height correction from LocalBoundsMinCm or LocalBoundsMaxCm. EveryFloorCell requires full support under each required floor contact; AnyFloor needs a contact, and back-wall or ceiling supports need touching faces in the declared direction.");
	}
	if (!FJsonSerializer::Serialize(Context, TJsonWriterFactory<>::Create(&Input.ContextJson)) || !FVoxelSceneEditing::BuildSchema(InContext.AllowedTypes, Input.ParametersSchemaJson, bIncludeObjects))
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

