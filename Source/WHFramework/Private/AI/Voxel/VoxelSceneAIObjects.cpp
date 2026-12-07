#include "AI/Voxel/VoxelSceneAIContract.h"

#include "Ability/Inventory/InventoryModule.h"
#include "Dom/JsonObject.h"
#include "Scene/Object/SceneObjectPlacement.h"
#include "Scene/Object/SceneObjectRecord.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/VoxelModule.h"

namespace
{
	const FName SceneObjectDomain(TEXT("Scene.Object"));
	constexpr int32 MaxObjectEdits = 64;

	FBox GetCollisionBounds(TConstArrayView<FSceneObjectCollisionBox> InBoxes)
	{
		FBox Bounds(ForceInit);
		for (const FSceneObjectCollisionBox& Box : InBoxes)
		{
			Bounds += Box.Bounds.TransformBy(Box.Transform);
		}
		return Bounds;
	}

	template<typename VectorType>
	TArray<TSharedPtr<FJsonValue>> Coordinates(const VectorType& InValue)
	{
		return {MakeShared<FJsonValueNumber>(InValue.X), MakeShared<FJsonValueNumber>(InValue.Y), MakeShared<FJsonValueNumber>(InValue.Z)};
	}

	bool ReadInteger(const FJsonObject& InJson, const TCHAR* InField, int32& OutValue)
	{
		double Value;
		if (!InJson.TryGetNumberField(InField, Value) || !FMath::IsFinite(Value) ||
			Value < MIN_int32 || Value > MAX_int32 || Value != FMath::TruncToDouble(Value)) return false;
		OutValue = static_cast<int32>(Value);
		return true;
	}

	bool IsWithinScope(const FVoxelSceneEditContext& InContext, const FIntVector& InLocal)
	{
		return InLocal.X >= InContext.Min.X && InLocal.Y >= InContext.Min.Y && InLocal.Z >= InContext.Min.Z &&
			InLocal.X < InContext.Max.X && InLocal.Y < InContext.Max.Y && InLocal.Z < InContext.Max.Z;
	}
}

bool FVoxelSceneAIContract::CaptureObjects(FVoxelSceneEditContext& InOutContext, const UVoxelModule& InVoxel,
	const UInventoryModule& InInventory, FString& OutError)
{
	TArray<TSharedPtr<FJsonValue>> Catalog;
	InOutContext.AllowedObjects.Reset();
	InOutContext.ObservedObjects.Reset();
	if (const FVoxelSceneObjectRegistry* Registry = InVoxel.GetSceneObjectRegistry())
	{
		TArray<FPrimaryAssetId> Ids;
		Registry->GetDefinitions().GetKeys(Ids);
		Ids.Sort([](const FPrimaryAssetId& A, const FPrimaryAssetId& B) { return A.ToString() < B.ToString(); });
		for (const FPrimaryAssetId& Id : Ids)
		{
			const FVoxelSceneObjectDataRuntime& Definition = Registry->GetDefinitions().FindChecked(Id);
			const UVoxelSceneObjectData* Source = Definition.Source.Get();
			const FInventoryItemDefinition* Item = InInventory.GetRegistry().Find(Id);
			if (!Source || !Item || Item->UsePolicy != EInventoryUsePolicy::PlaceSceneObject ||
				Item->PlaceableSceneObject != Id) continue;
			const FString Type = Id.ToString();
			InOutContext.AllowedObjects.Add(Type);
			const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetStringField(TEXT("Type"), Type);
			Json->SetStringField(TEXT("Name"), (Source->DisplayName.IsEmpty() ? Source->Name : Source->DisplayName).ToString());
			Json->SetStringField(TEXT("Description"), Source->Detail.ToString());
			Json->SetStringField(TEXT("Use"), Definition.UseAction.ToString());
			Json->SetArrayField(TEXT("DimensionsInCells"), Coordinates(Definition.Dimensions));
			Json->SetArrayField(TEXT("LocalBoundsMinCm"), Coordinates(Source->LocalBounds.Min));
			Json->SetArrayField(TEXT("LocalBoundsMaxCm"), Coordinates(Source->LocalBounds.Max));
			Json->SetStringField(TEXT("Support"), StaticEnum<EVoxelSceneObjectSupportMode>()->GetNameStringByValue(static_cast<int64>(Definition.SupportMode)));
			Json->SetArrayField(TEXT("BackSupportDirection"), Coordinates(Definition.BackSupportDirection));
			Json->SetBoolField(TEXT("FloorAnchored"), Source->UsesFloorAnchor());
			TArray<FSceneObjectCollisionBox> CollisionBoxes;
			if (Source->GetPlacementCollisionBoxes(FTransform::Identity, 0.f, {}, CollisionBoxes) && !CollisionBoxes.IsEmpty())
			{
				const FBox CollisionBounds = GetCollisionBounds(CollisionBoxes);
				const FVector FloorOffset(0.0, 0.0, Source->UsesFloorAnchor() ? -CollisionBounds.Min.Z : 0.0);
				const FBox InstalledBounds = CollisionBounds.ShiftBy(FloorOffset);
				const TSharedRef<FJsonObject> Envelope = MakeShared<FJsonObject>();
				Envelope->SetArrayField(TEXT("Min"), Coordinates(InstalledBounds.Min));
				Envelope->SetArrayField(TEXT("Max"), Coordinates(InstalledBounds.Max));
				Json->SetObjectField(TEXT("PlacementCollisionBoundsCm"), Envelope);
				if (CollisionBoxes.Num() <= 16)
				{
					TArray<TSharedPtr<FJsonValue>> Collision;
					for (const FSceneObjectCollisionBox& Box : CollisionBoxes)
					{
						const FBox Bounds = Box.Bounds.TransformBy(Box.Transform).ShiftBy(FloorOffset);
						const TSharedRef<FJsonObject> Part = MakeShared<FJsonObject>();
						Part->SetArrayField(TEXT("Min"), Coordinates(Bounds.Min));
						Part->SetArrayField(TEXT("Max"), Coordinates(Bounds.Max));
						Collision.Add(MakeShared<FJsonValueObject>(Part));
					}
					Json->SetArrayField(TEXT("PlacementCollisionBoxesCm"), Collision);
				}
			}
			TArray<TSharedPtr<FJsonValue>> Footprint;
			for (const FVoxelSceneObjectPart& Part : Definition.Parts)
			{
				TArray<TSharedPtr<FJsonValue>> Offset = Coordinates(Part.Offset);
				Offset.Add(MakeShared<FJsonValueBoolean>(Part.bNeedsFloor));
				Footprint.Add(MakeShared<FJsonValueArray>(MoveTemp(Offset)));
			}
			Json->SetArrayField(TEXT("Footprint"), Footprint);
			TArray<TSharedPtr<FJsonValue>> Meshes;
			TArray<FSceneObjectVisualPart> Parts;
			Source->GetPreviewVisualParts(Parts);
			for (const FSceneObjectVisualPart& Part : Parts)
			{
				if (!Part.Mesh.IsNull()) Meshes.Add(MakeShared<FJsonValueString>(Part.Mesh.ToSoftObjectPath().GetAssetName()));
			}
			Json->SetArrayField(TEXT("VisualMeshes"), Meshes);
			Catalog.Add(MakeShared<FJsonValueObject>(Json));
		}
	}

	TArray<TSharedPtr<FJsonValue>> Objects;
	const auto AddObject = [&InOutContext, &Objects](const FSceneObjectRecord& InObject, const uint64* InRevision)
	{
		if (!InObject.bVoxelGrid || InObject.VoxelAnchor.Z < 0) return;
		const FString Type = InObject.ObjectData.ToString();
		const FIntVector Local = InObject.VoxelAnchor - InOutContext.Origin;
		const bool bEditable = InRevision && IsWithinScope(InOutContext, Local) && InOutContext.AllowedObjects.Contains(Type);
		if (bEditable) InOutContext.ObservedObjects.Add(InObject.Id, *InRevision);
		const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("Id"), InObject.Id.ToString(EGuidFormats::Digits));
		Json->SetStringField(TEXT("Type"), Type);
		Json->SetArrayField(TEXT("Anchor"), Coordinates(Local));
		Json->SetNumberField(TEXT("Yaw"), FMath::RoundToInt(InObject.Transform.Rotator().Yaw / 90.0) & 3);
		Json->SetBoolField(TEXT("Editable"), bEditable);
		Json->SetBoolField(TEXT("Active"), InObject.bActive);
		Json->SetBoolField(TEXT("Locked"), InObject.bLocked);
		Objects.Add(MakeShared<FJsonValueObject>(Json));
	};
	TArray<FInventoryDomainRecord> Records;
	InInventory.GetRecords().Enumerate(SceneObjectDomain, Records);
	for (const FInventoryDomainRecord& Record : Records)
	{
		if (Record.bDeleted) continue;
		FSceneObjectRecord Object;
		if (!FSceneObjectRecordCodec::Decode(Record.Bytes, Object, OutError)) return false;
		AddObject(Object, &Record.Revision);
	}
	TArray<FSceneObjectRecord> TransientObjects;
	if (!InVoxel.GatherPrefabTransientObjects(TransientObjects, OutError)) return false;
	for (const FSceneObjectRecord& Object : TransientObjects) AddObject(Object, nullptr);

	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetArrayField(TEXT("Catalog"), Catalog);
	Json->SetArrayField(TEXT("Instances"), Objects);
	Json->SetNumberField(TEXT("MaxObjectEdits"), MaxObjectEdits);
	InOutContext.ObjectContextJson.Reset();
	return FJsonSerializer::Serialize(Json, TJsonWriterFactory<>::Create(&InOutContext.ObjectContextJson));
}

bool FVoxelSceneAIContract::BuildObjectChanges(const FVoxelSceneEditContext& InContext, UVoxelModule& InVoxel,
	const UInventoryModule& InInventory, const FString& InArguments, FInventoryBatchRequest& OutBatch,
	TArray<FIntVector>& OutPreview, FString& OutError)
{
	OutPreview.Reset();
	TSharedPtr<FJsonObject> Root;
	const TArray<TSharedPtr<FJsonValue>>* Edits = nullptr;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InArguments), Root) || !Root ||
		!Root->TryGetArrayField(TEXT("Objects"), Edits) || Edits->Num() > MaxObjectEdits)
	{
		OutError = TEXT("The scene object proposal is invalid or exceeds its limits.");
		return false;
	}
	TSet<FGuid> Seen;
	struct FProposedPlacement
	{
		FPrimaryAssetId Type;
		FIntVector Anchor;
		TArray<FSceneObjectCollisionBox> Boxes;
	};
	TArray<FProposedPlacement> Placements;
	for (const TSharedPtr<FJsonValue>& Entry : *Edits)
	{
		const TSharedPtr<FJsonObject>* Json = nullptr;
		FString Action;
		FString Id;
		FString Type;
		FIntVector Local;
		int32 Yaw;
		if (!Entry || !Entry->TryGetObject(Json) || !Json || !*Json || (*Json)->Values.Num() != 7 ||
			!(*Json)->TryGetStringField(TEXT("Action"), Action) || !(*Json)->TryGetStringField(TEXT("Id"), Id) ||
			!(*Json)->TryGetStringField(TEXT("Type"), Type) || !ReadInteger(**Json, TEXT("X"), Local.X) ||
			!ReadInteger(**Json, TEXT("Y"), Local.Y) || !ReadInteger(**Json, TEXT("Z"), Local.Z) ||
			!ReadInteger(**Json, TEXT("Yaw"), Yaw) || Yaw < 0 || Yaw > 3 ||
			(Action != TEXT("Place") && Action != TEXT("Move") && Action != TEXT("Remove")))
		{
			OutError = TEXT("A scene object edit has an invalid action, identity, anchor or yaw.");
			return false;
		}
		const bool bPlace = Action == TEXT("Place");
		const bool bRemove = Action == TEXT("Remove");
		FSceneObjectRecord Object;
		uint64 Revision = 0;
		if (bPlace)
		{
			if (!Id.IsEmpty() || !InContext.AllowedObjects.Contains(Type))
			{
				OutError = TEXT("A new object must use a catalog type and an empty instance ID.");
				return false;
			}
			Object.Id = FGuid::NewGuid();
			Object.ObjectData = FPrimaryAssetId(Type);
			const FInventoryItemDefinition* Item = InInventory.GetRegistry().Find(Object.ObjectData);
			if (!Item || Item->UsePolicy != EInventoryUsePolicy::PlaceSceneObject || Item->PlaceableSceneObject != Object.ObjectData)
			{
				OutError = TEXT("The selected scene object is no longer placeable.");
				return false;
			}
			Object.ActorClass = Item->SceneObjectClass;
			Object.bVoxelGrid = true;
		}
		else
		{
			if (!FGuid::ParseExact(Id, EGuidFormats::Digits, Object.Id) || Seen.Contains(Object.Id))
			{
				OutError = TEXT("An existing scene object ID is invalid or repeated.");
				return false;
			}
			Seen.Add(Object.Id);
			const uint64* Expected = InContext.ObservedObjects.Find(Object.Id);
			const FInventoryDomainRecord* Current = InInventory.GetRecords().Find(SceneObjectDomain, Object.Id);
			if (!Expected || !Current || Current->bDeleted || Current->Revision != *Expected ||
				!FSceneObjectRecordCodec::Decode(Current->Bytes, Object, OutError) || Object.ObjectData.ToString() != Type)
			{
				OutError = TEXT("The target object is protected, changed, or does not match the requested type.");
				return false;
			}
			Revision = *Expected;
		}
		const FVoxelSceneObjectDataRuntime* Definition = InVoxel.FindSceneObjectDefinition(Object.ObjectData);
		const UVoxelSceneObjectData* Source = Definition ? Definition->Source.Get() : nullptr;
		if (!Source || !IsWithinScope(InContext, Local))
		{
			OutError = TEXT("The scene object has no placement definition or its anchor is outside the edit scope.");
			return false;
		}
		const FIntVector Anchor = bRemove ? Object.VoxelAnchor : InContext.Origin + Local;
		const uint8 Orientation = bRemove ? (FMath::RoundToInt(Object.Transform.Rotator().Yaw / 90.0) & 3) : Yaw;
		if (!bRemove)
		{
			if (!Source->TryGetPlacementTransform(Anchor, Orientation, InVoxel.BlockSize(), Source->UsesFloorAnchor(), Object.Transform))
			{
				OutError = TEXT("The scene object cannot be placed at the proposed anchor.");
				return false;
			}
			TArray<FSceneObjectCollisionBox> Boxes;
			if ((Object.bCollisionEnabled || Source->UsesFloorAnchor()) &&
				!Source->GetPlacementCollisionBoxes(Object.Transform, Object.MotionAlpha, Object.State, Boxes))
			{
				OutError = FString::Printf(TEXT("Placement collision is unavailable for %s."), *Type);
				return false;
			}
			if (Source->UsesFloorAnchor())
			{
				if (Boxes.IsEmpty())
				{
					OutError = FString::Printf(TEXT("%s has no collision floor for the proposed placement."), *Type);
					return false;
				}
				const double FloorZ = GetCollisionBounds(Boxes).Min.Z;
				const FVector FloorAdjustment(0.0, 0.0, Anchor.Z * InVoxel.BlockSize() - FloorZ);
				Object.Transform.AddToTranslation(FloorAdjustment);
				for (FSceneObjectCollisionBox& Box : Boxes) Box.Transform.AddToTranslation(FloorAdjustment);
			}
			if (Object.bCollisionEnabled)
			{
				for (const FProposedPlacement& Previous : Placements)
				{
					for (const FSceneObjectCollisionBox& Box : Boxes)
					{
						for (const FSceneObjectCollisionBox& Other : Previous.Boxes)
						{
							if (FSceneObjectPlacement::QueryBoxes(Box.Bounds, Box.Transform, Other.Bounds, Other.Transform) == ESceneObjectPlacementOverlap::Clear) continue;
							OutError = FString::Printf(TEXT("%s at %s overlaps %s at %s."), *Type, *Local.ToString(),
								*Previous.Type.ToString(), *(Previous.Anchor - InContext.Origin).ToString());
							return false;
						}
					}
				}
				Placements.Add({Object.ObjectData, Anchor, MoveTemp(Boxes)});
			}
			Object.VoxelAnchor = Anchor;
			Object.Supports.Reset();
		}
		for (const FVoxelSceneObjectPart& Part : Definition->Parts)
		{
			const FIntVector Cell = Anchor + FVoxelSceneObjectRegistry::Rotate(Part.Offset, Orientation);
			FVoxelBlockState Block;
			if (Cell.Z < 0 || !IsWithinScope(InContext, Cell - InContext.Origin) ||
				!InVoxel.GetRuntime()->TryGetBlock(Cell, Block))
			{
				OutError = TEXT("A scene object footprint crosses the edit scope or includes unloaded cells.");
				return false;
			}
			OutPreview.Add(Cell);
		}
		FInventoryDomainRedo& Change = OutBatch.DomainChanges.AddDefaulted_GetRef();
		Change.Domain = SceneObjectDomain;
		Change.EntityId = Object.Id;
		Change.ExpectedRevision = Revision;
		Change.TargetRevision = Revision + 1;
		Change.bDelete = bRemove;
		if (!bRemove && !FSceneObjectRecordCodec::Encode(Object, Change.AfterBytes, OutError)) return false;
	}
	OutError.Reset();
	return true;
}
