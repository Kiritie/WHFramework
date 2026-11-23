#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Ability/Inventory/InventoryItemTypes.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"

#include "Voxel/Runtime/VoxelWorldRuntime.h"



FIntVector FVoxelSceneObjectRegistry::Rotate(const FIntVector& InOffset, uint8 InYaw)
{
	switch (InYaw & 3)
	{
		case 1: return FIntVector(-InOffset.Y, InOffset.X, InOffset.Z);
		case 2: return FIntVector(-InOffset.X, -InOffset.Y, InOffset.Z);
		case 3: return FIntVector(InOffset.Y, -InOffset.X, InOffset.Z);
		default: return InOffset;
	}
}

int32 FVoxelSceneObjectRegistry::FindPartAtCell(const FVoxelSceneObjectDataRuntime& InDefinition, const FIntVector& InAnchor, uint8 InYaw, const FIntVector& InCell)
{
	const int64 OffsetX = int64(InCell.X) - InAnchor.X;
	const int64 OffsetY = int64(InCell.Y) - InAnchor.Y;
	const int64 OffsetZ = int64(InCell.Z) - InAnchor.Z;
	if (FMath::Abs(OffsetX) > MaximumPartOffsetCells || FMath::Abs(OffsetY) > MaximumPartOffsetCells ||
		FMath::Abs(OffsetZ) > MaximumPartOffsetCells)
	{
		return INDEX_NONE;
	}
	const FIntVector Offset = Rotate(FIntVector(int32(OffsetX), int32(OffsetY), int32(OffsetZ)), uint8(0 - InYaw));
	if (Offset.X < InDefinition.MinPartOffset.X || Offset.Y < InDefinition.MinPartOffset.Y || Offset.Z < InDefinition.MinPartOffset.Z ||
		Offset.X > InDefinition.MaxPartOffset.X || Offset.Y > InDefinition.MaxPartOffset.Y || Offset.Z > InDefinition.MaxPartOffset.Z)
	{
		return INDEX_NONE;
	}
	for (int32 Part = 0; Part < InDefinition.Parts.Num(); ++Part)
	{
		if (Offset == InDefinition.Parts[Part].Offset)
		{
			return Part;
		}
	}
	return INDEX_NONE;
}

void FVoxelSceneObjectRegistry::Reset()
{
	Definitions.Reset();
}

bool FVoxelSceneObjectRegistry::Build(const TArray<UVoxelSceneObjectData*>& InDefinitions, FString& OutError)
{
	FVoxelSceneObjectRegistry Candidate;
	for (UVoxelSceneObjectData* Source : InDefinitions)
	{
		if (!Source ||
			Source->Footprint.Num() > MaximumFootprintCells || (!Source->Footprint.IsEmpty() && Source->Footprint[0].Offset != FIntVector::ZeroValue))
		{
			OutError = TEXT("Invalid scene object identity, anchor or footprint size");
			return false;
		}
		const FPrimaryAssetId AssetId = Source->GetPrimaryAssetId();
		if (!AssetId.IsValid() || AssetId.PrimaryAssetType != FPrimaryAssetType(TEXT("SceneObject")) || Candidate.Definitions.Contains(AssetId))
		{
			OutError = TEXT("Invalid or duplicate scene object asset identity: ") + AssetId.ToString();
			return false;
		}
		FVoxelSceneObjectDataRuntime Definition;
		Definition.Id = AssetId;
		Definition.UseAction = Source->UseAction;
		Definition.Source = Source;
		Definition.Parts = Source->Footprint;
		Definition.bSwitch = Source->bSwitch;
		Definition.SupportMode = Source->SupportMode;
		Definition.Dimensions = Source->Dimensions;
		Definition.BackSupportDirection = Source->BackSupportDirection;
		if (Definition.Dimensions.GetMin() < 1 || Definition.Dimensions.GetMax() > 64 || FMath::Abs(Definition.BackSupportDirection.X) + FMath::Abs(Definition.BackSupportDirection.Y) + FMath::Abs(Definition.BackSupportDirection.Z) != 1)
		{
			OutError = TEXT("Invalid scene object dimensions or support direction");
			return false;
		}
		TSet<FIntVector> Offsets;
		for (const FVoxelSceneObjectPart& Part : Definition.Parts)
		{
			if (Offsets.Contains(Part.Offset) || Part.Offset.GetAbsMax() > MaximumPartOffsetCells)
			{
				OutError = TEXT("Invalid scene object footprint: ") + AssetId.ToString();
				return false;
			}
			Offsets.Add(Part.Offset);
			Definition.MinPartOffset = Definition.MinPartOffset.ComponentMin(Part.Offset);
			Definition.MaxPartOffset = Definition.MaxPartOffset.ComponentMax(Part.Offset);
		}
		Candidate.Definitions.Add(AssetId, MoveTemp(Definition));
	}
	*this = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

const FVoxelSceneObjectDataRuntime* FVoxelSceneObjectRegistry::Find(const FPrimaryAssetId& InId) const
{
	return Definitions.Find(InId);
}

bool FVoxelSceneObjectRegistry::HasSupport(const FVoxelSceneObjectDataRuntime& InDefinition, const FIntVector& InAnchor, uint8 InYaw, const FVoxelRegistrySnapshot& InBlocks, const FVoxelShapeRegistry& InShapes, TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InRead, bool& OutReady)
{
	OutReady = true;
	if (InDefinition.SupportMode == EVoxelSceneObjectSupportMode::None)
	{
		return true;
	}
	if (InDefinition.Parts.IsEmpty()) return false;
	TSet<FIntVector> Occupied;
	for (const FVoxelSceneObjectPart& Part : InDefinition.Parts)
	{
		Occupied.Add(Part.Offset);
	}
	auto Supported = [&](const FIntVector& Local, const FIntVector& Direction)
	{
		const FIntVector RotatedDirection = FVoxelSceneObjectRegistry::Rotate(Direction, InYaw);
		FVoxelBlockState State;
		if (!InRead(InAnchor + FVoxelSceneObjectRegistry::Rotate(Local + Direction, InYaw), State))
		{
			OutReady = false;
			return false;
		}
		const FVoxelRuntimeDefinition* Block = InBlocks.Find(State.TypeId);
		const uint8 Face = RotatedDirection.X > 0 ? 1 : RotatedDirection.X < 0 ? 0 : RotatedDirection.Y > 0 ? 3 : RotatedDirection.Y < 0 ? 2 : RotatedDirection.Z > 0 ? 5 : 4;
		if (!Block || !Block->bSolid) return false;
		const FVoxelResolvedShape& Shape = Block->GetShape(InShapes, State.State);
		// Default shapes derive occlusion from selection geometry, which may have no collision.
		const int32 Axis = Face / 2;
		const int32 First = (Axis + 1) % 3;
		const int32 Second = (Axis + 2) % 3;
		TArray<FBox, TInlineAllocator<8>> FaceBoxes;
		for (const FBox& Box : Shape.CollisionBoxes)
		{
			const double MinDepth = (Face & 1) ? 1.0 - Box.Max[Axis] : Box.Min[Axis];
			const double MaxDepth = (Face & 1) ? 1.0 - Box.Min[Axis] : Box.Max[Axis];
			FaceBoxes.Emplace(FVector(Box.Min[First], Box.Min[Second], MinDepth), FVector(Box.Max[First], Box.Max[Second], MaxDepth));
		}
		return FVoxelShapeRegistry::HasFullCollisionTop(FaceBoxes);
	};
	bool bAnyFloor = false;
	bool bEveryFloor = true;
	bool bAnyBack = false;
	bool bAnyCeiling = false;
	const bool bNeedsFloor = InDefinition.SupportMode == EVoxelSceneObjectSupportMode::AnyFloor || InDefinition.SupportMode == EVoxelSceneObjectSupportMode::EveryFloorCell || InDefinition.SupportMode == EVoxelSceneObjectSupportMode::FloorAndBackWall;
	const bool bNeedsBack = InDefinition.SupportMode == EVoxelSceneObjectSupportMode::BackWall || InDefinition.SupportMode == EVoxelSceneObjectSupportMode::FloorAndBackWall;
	const bool bExplicitFloor = InDefinition.Parts.ContainsByPredicate([](const FVoxelSceneObjectPart& Part) { return Part.bNeedsFloor; });
	for (const FVoxelSceneObjectPart& Part : InDefinition.Parts)
	{
		if (bNeedsFloor && (bExplicitFloor ? Part.bNeedsFloor : !Occupied.Contains(Part.Offset - FIntVector(0, 0, 1))))
		{
			const bool bSolid = Supported(Part.Offset, FIntVector(0, 0, -1));
			bAnyFloor |= bSolid;
			bEveryFloor &= bSolid;
		}
		if (bNeedsBack && !Occupied.Contains(Part.Offset + InDefinition.BackSupportDirection))
		{
			bAnyBack |= Supported(Part.Offset, InDefinition.BackSupportDirection);
		}
		if (InDefinition.SupportMode == EVoxelSceneObjectSupportMode::Ceiling && !Occupied.Contains(Part.Offset + FIntVector(0, 0, 1)))
		{
			bAnyCeiling |= Supported(Part.Offset, FIntVector(0, 0, 1));
		}
	}
	switch (InDefinition.SupportMode)
	{
		case EVoxelSceneObjectSupportMode::AnyFloor: return bAnyFloor;
		case EVoxelSceneObjectSupportMode::EveryFloorCell: return bEveryFloor;
		case EVoxelSceneObjectSupportMode::BackWall: return bAnyBack;
		case EVoxelSceneObjectSupportMode::Ceiling: return bAnyCeiling;
		case EVoxelSceneObjectSupportMode::FloorAndBackWall: return bAnyFloor && bAnyBack;
		default: return true;
	}
}
