#include "Scene/Object/SceneObjectData.h"
#include "Asset/AssetModuleStatics.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSocket.h"
#include "PhysicsEngine/BodySetup.h"
#include "Voxel/VoxelModule.h"

namespace
{
	ESceneObjectPlacementOverlap QueryCollisionBoxes(const UWorld& InWorld, const TArray<FSceneObjectCollisionBox>& InBoxes,
		const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery, bool bInRequireVoxelTerrain,
		const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)>* InReadBlock = nullptr,
		const FVoxelCustomSourceGather* InGatherCustom = nullptr, FString* OutError = nullptr)
	{
		const UVoxelModule* Voxels = UVoxelModule::GetPtr(InWorld.GetWorld());
		if (bInRequireVoxelTerrain && (!Voxels || !Voxels->IsReady())) return ESceneObjectPlacementOverlap::Invalid;
		for (const FSceneObjectCollisionBox& Box : InBoxes)
		{
			const ESceneObjectPlacementOverlap Actors = FSceneObjectPlacement::QueryActors(InWorld, Box.Bounds, Box.Transform, InObjects, 0.1, InQuery, bInRequireVoxelTerrain);
			if (Actors != ESceneObjectPlacementOverlap::Clear)
			{
				if (OutError && Actors == ESceneObjectPlacementOverlap::Overlap) *OutError = TEXT("SceneObject.ExistingActorOverlap");
				return Actors;
			}
			if (bInRequireVoxelTerrain)
			{
				const ESceneObjectPlacementOverlap Terrain = InReadBlock ?
					FSceneObjectPlacement::QueryTerrainWithBlockReader(*Voxels, Box.Bounds, Box.Transform, *InReadBlock, InGatherCustom, OutError) :
					FSceneObjectPlacement::QueryTerrain(*Voxels, Box.Bounds, Box.Transform);
				if (Terrain != ESceneObjectPlacementOverlap::Clear) return Terrain;
			}
		}
		return ESceneObjectPlacementOverlap::Clear;
	}
}

USceneObjectData::USceneObjectData()
{
	Type = TEXT("SceneObject");
}

EAbilityItemType USceneObjectData::GetItemType() const
{
	return EAbilityItemType::Object;
}

USceneObjectData* USceneObjectData::ResolveAsset(const FPrimaryAssetId& InAssetId, USceneObjectData* InExisting)
{
	if (!InAssetId.IsValid()) return nullptr;
	if (InExisting && InExisting->GetPrimaryAssetId() == InAssetId) return InExisting;
	USceneObjectData* Data = UAssetModuleStatics::LoadPrimaryAsset<USceneObjectData>(InAssetId, false);
	return Data && Data->GetPrimaryAssetId() == InAssetId ? Data : nullptr;
}

const FSceneObjectVisualPart* USceneObjectData::FindVisualPartById(const FGuid& InId) const
{
	if (!InId.IsValid()) return nullptr;
	const FSceneObjectVisualPart* Found = nullptr;
	for (const FSceneObjectVisualPart& Part : VisualParts)
	{
		if (Part.Id != InId) continue;
		if (Found) return nullptr;
		Found = &Part;
	}
	return Found;
}

bool USceneObjectData::GetPreviewVisualParts(TArray<FSceneObjectVisualPart>& OutParts) const
{
	OutParts = VisualParts;
	return !OutParts.IsEmpty();
}

bool USceneObjectData::GetSocketTransform(const FSceneObjectSocketReference& InSocket, const FTransform& InTransform, float InAlpha, FTransform& OutTransform) const
{
	if (InSocket.SocketName.IsNone() || !InTransform.IsValid() || !FMath::IsFinite(InAlpha) || InAlpha < 0.f || InAlpha > 1.f) return false;
	const FSceneObjectVisualPart* Part = FindVisualPartById(InSocket.PartId);
	const UStaticMesh* StaticMesh = Part ? Part->Mesh.LoadSynchronous() : nullptr;
	const UStaticMeshSocket* Socket = nullptr;
	if (StaticMesh)
	{
		for (const UStaticMeshSocket* Candidate : StaticMesh->Sockets)
		{
			if (!Candidate || Candidate->SocketName != InSocket.SocketName) continue;
			if (Socket) return false;
			Socket = Candidate;
		}
	}
	if (!Socket) return false;
	const FTransform SocketTransform(Socket->RelativeRotation, Socket->RelativeLocation, Socket->RelativeScale);
	const FTransform PartTransform(FQuat::Slerp(Part->ClosedRotation.Quaternion(), Part->OpenRotation.Quaternion(), InAlpha),
		FMath::Lerp(Part->ClosedOffset, Part->OpenOffset, InAlpha), Part->Scale);
	OutTransform = SocketTransform * PartTransform * InTransform;
	return true;
}

const FSceneObjectInteractionSocket* USceneObjectData::FindInteractionSocket(FName InName) const
{
	if (InName.IsNone()) return nullptr;
	const FSceneObjectInteractionSocket* Found = nullptr;
	for (const FSceneObjectInteractionSocket& Entry : InteractionSockets)
	{
		if (Entry.Name != InName) continue;
		if (Found) return nullptr;
		Found = &Entry;
	}
	return Found;
}

bool USceneObjectData::GetInteractionSocketTransform(FName InName, const FTransform& InTransform, float InAlpha, FTransform& OutTransform) const
{
	const FSceneObjectInteractionSocket* Found = FindInteractionSocket(InName);
	return Found && GetSocketTransform(Found->Socket, InTransform, InAlpha, OutTransform);
}

FBox USceneObjectData::GetWorldBounds(const FTransform& InstanceTransform) const
{
	return LocalBounds.IsValid ? LocalBounds.TransformBy(InstanceTransform) : FBox(ForceInit);
}

bool USceneObjectData::AppendMeshCollisionBoxes(const TSoftObjectPtr<UStaticMesh>& InMesh, const FTransform& InMeshTransform,
	const FTransform& InTransform, int32 InPartIndex, TArray<FSceneObjectCollisionBox>& OutBoxes, const FGuid& InPartId)
{
	if (InMesh.IsNull()) return true;
	const UStaticMesh* StaticMesh = InMesh.LoadSynchronous();
	const UBodySetup* Body = StaticMesh ? StaticMesh->GetBodySetup() : nullptr;
	if (!Body || Body->AggGeom.GetElementCount() != Body->AggGeom.BoxElems.Num()) return false;
	for (const FKBoxElem& Element : Body->AggGeom.BoxElems)
	{
		const FVector Extent(Element.X * 0.5, Element.Y * 0.5, Element.Z * 0.5);
		FSceneObjectCollisionBox& Box = OutBoxes.AddDefaulted_GetRef();
		Box.Bounds = FBox(-Extent, Extent);
		Box.Transform = FTransform(Element.Rotation, Element.Center) * InMeshTransform * InTransform;
		Box.PartIndex = InPartIndex;
		Box.PartId = InPartId;
	}
	return true;
}

bool USceneObjectData::GetCollisionBoxes(const FTransform& InTransform, float InAlpha, TArray<FSceneObjectCollisionBox>& OutBoxes,
	ESceneObjectCollisionParts InParts) const
{
	OutBoxes.Reset();
	if (InParts == ESceneObjectCollisionParts::None || !InTransform.IsValid() || InTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER ||
		!FMath::IsFinite(InAlpha) || InAlpha < 0.f || InAlpha > 1.f) return false;
	for (int32 PartIndex = 0; PartIndex < VisualParts.Num(); ++PartIndex)
	{
		const FSceneObjectVisualPart& Part = VisualParts[PartIndex];
		const bool bMoving = !Part.ClosedOffset.Equals(Part.OpenOffset) || !Part.ClosedRotation.Equals(Part.OpenRotation);
		if ((InParts == ESceneObjectCollisionParts::Moving && !bMoving) || (InParts == ESceneObjectCollisionParts::Stationary && bMoving)) continue;
		const FTransform Transform(FQuat::Slerp(Part.ClosedRotation.Quaternion(), Part.OpenRotation.Quaternion(), InAlpha),
			FMath::Lerp(Part.ClosedOffset, Part.OpenOffset, InAlpha), Part.Scale);
		if (!AppendMeshCollisionBoxes(Part.Mesh, Transform, InTransform, PartIndex, OutBoxes, Part.Id)) return false;
	}
	return true;
}

bool USceneObjectData::GetPlacementCollisionBoxes(const FTransform& InTransform, float InAlpha,
	TConstArrayView<uint8> InState, TArray<FSceneObjectCollisionBox>& OutBoxes) const
{
	return GetCollisionBoxes(InTransform, InAlpha, OutBoxes);
}

bool USceneObjectData::HasPlacementCollisionChanged(TConstArrayView<uint8> InPrevious, TConstArrayView<uint8> InNext) const
{
	return false;
}

ESceneObjectPlacementOverlap USceneObjectData::QueryPlacement(const UWorld& InWorld, const FTransform& InTransform,
	const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery, float InAlpha, bool bInRequireVoxelTerrain, TConstArrayView<uint8> InState) const
{
	TArray<FSceneObjectCollisionBox> Boxes;
	if (!GetPlacementCollisionBoxes(InTransform, InAlpha, InState, Boxes)) return ESceneObjectPlacementOverlap::Invalid;
	return QueryCollisionBoxes(InWorld, Boxes, InObjects, InQuery, bInRequireVoxelTerrain);
}

ESceneObjectPlacementOverlap USceneObjectData::QueryMovingParts(const UWorld& InWorld, const FTransform& InTransform, float InAlpha,
	const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery, bool bInRequireVoxelTerrain) const
{
	TArray<FSceneObjectCollisionBox> Boxes;
	if (!GetCollisionBoxes(InTransform, InAlpha, Boxes, ESceneObjectCollisionParts::Moving)) return ESceneObjectPlacementOverlap::Invalid;
	return QueryCollisionBoxes(InWorld, Boxes, InObjects, InQuery, bInRequireVoxelTerrain);
}

ESceneObjectPlacementOverlap USceneObjectData::QueryPlacementWithBlockReader(const UWorld& InWorld, const FTransform& InTransform,
	const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery, float InAlpha,
	TConstArrayView<uint8> InState, TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InReadBlock,
	const FVoxelCustomSourceGather* InGatherCustom, FString* OutError) const
{
	TArray<FSceneObjectCollisionBox> Boxes;
	if (!GetPlacementCollisionBoxes(InTransform, InAlpha, InState, Boxes)) return ESceneObjectPlacementOverlap::Invalid;
	return QueryCollisionBoxes(InWorld, Boxes, InObjects, InQuery, true, &InReadBlock, InGatherCustom, OutError);
}
