#include "Scene/Object/SceneObjectSupportGeometry.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Chaos/TriangleMeshImplicitObject.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/OverlapResult.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "PhysicsEngine/BodySetup.h"
#include "Scene/Actor/SceneActorInterface.h"
#include "Scene/Object/SceneObjectActor.h"
#include "Scene/Object/SceneObjectData.h"
#include "Scene/Object/SceneObjectRecord.h"
#include "Scene/Object/Voxel/VoxelSceneObjectData.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Components/VoxelCollisionComponent.h"
#include "Voxel/Geometry/VoxelShapeTypes.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/VoxelModule.h"

ESceneObjectSupportQuery FSceneObjectSupportGeometry::CollectPlacement(const UWorld& InWorld, const UVoxelSceneObjectData& InData,
	FSceneObjectRecord& InOutRecord, const AActor* InIgnoredActor,
	const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)>* InReadBlock,
	const FVoxelCustomSourceGather* InGatherCustom, FString& OutError,
	TConstArrayView<FSceneObjectCandidateSupport> InCandidates, const TSet<FGuid>* InReplacedActors)
{
	TArray<FVoxelSceneObjectPart> Footprint;
	bool bWorldTree = false;
	if (!InData.GetPlacementFootprint(InOutRecord.State, Footprint, bWorldTree)) return ESceneObjectSupportQuery::Invalid;
	if (bWorldTree)
	{
		return InData.CollectWorldTreeSupports(InWorld, InOutRecord, InReadBlock, OutError, InCandidates, InReplacedActors)
			? ESceneObjectSupportQuery::Ready : ESceneObjectSupportQuery::Invalid;
	}
	if (InData.SupportMode == EVoxelSceneObjectSupportMode::None) return ESceneObjectSupportQuery::Ready;
	TArray<FSceneObjectCollisionBox> Boxes;
	if (!InData.GetPlacementCollisionBoxes(InOutRecord.Transform, InOutRecord.MotionAlpha, InOutRecord.State, Boxes))
		return ESceneObjectSupportQuery::Invalid;
	const UVoxelModule* Voxels = UVoxelModule::GetPtr(InWorld.GetWorld());
	if (InOutRecord.bVoxelGrid && (!Voxels || !InReadBlock)) return ESceneObjectSupportQuery::NeedsData;
	const double Size = Voxels ? Voxels->BlockSize() : 0.0;
	const uint8 Yaw = uint8(FMath::RoundToInt(InOutRecord.Transform.Rotator().Yaw / 90.0)) & 3;
	struct FFloorCoverage { TArray<TArray<FVector2D>> Targets; TArray<TArray<FVector2D>> Contacts; };
	TMap<FIntVector, FFloorCoverage> FloorCells;
	FBox GridBounds(ForceInit);
	FIntVector MinimumOffset = FIntVector::ZeroValue;
	uint64 CoverageBytes = 0;
	constexpr uint64 MaxCoverageBytes = 8 * 1024 * 1024;
	if (InData.SupportMode == EVoxelSceneObjectSupportMode::EveryFloorCell)
	{
		if (Footprint.Num() > FSceneObjectRecordCodec::MaximumSupportContacts)
		{ OutError = TEXT("SceneObject.FootprintCapacity"); return ESceneObjectSupportQuery::Invalid; }
		if (!InOutRecord.bVoxelGrid && (!InData.GetPlacementGridBounds(InOutRecord.State, GridBounds) || InData.Dimensions.GetMin() <= 0))
		{ OutError = TEXT("SceneObject.OrdinaryFootprintSupportUnavailable"); return ESceneObjectSupportQuery::Invalid; }
		TSet<FIntVector> Occupied;
		if (!Footprint.IsEmpty()) MinimumOffset = Footprint[0].Offset;
		for (const FVoxelSceneObjectPart& Part : Footprint)
		{
			Occupied.Add(Part.Offset);
			MinimumOffset = MinimumOffset.ComponentMin(Part.Offset);
		}
		if (!InOutRecord.bVoxelGrid)
			for (const FVoxelSceneObjectPart& Part : Footprint)
			{
				const FIntVector Relative = Part.Offset - MinimumOffset;
				if (Relative.X >= InData.Dimensions.X || Relative.Y >= InData.Dimensions.Y || Relative.Z >= InData.Dimensions.Z)
				{ OutError = TEXT("SceneObject.FootprintOutsideDimensions"); return ESceneObjectSupportQuery::Invalid; }
			}
		const bool bExplicit = Footprint.ContainsByPredicate([](const FVoxelSceneObjectPart& Part) { return Part.bNeedsFloor; });
		for (const FVoxelSceneObjectPart& Part : Footprint)
			if (bExplicit ? Part.bNeedsFloor : !Occupied.Contains(Part.Offset - FIntVector(0, 0, 1)))
				FloorCells.FindOrAdd(InOutRecord.bVoxelGrid ? InOutRecord.VoxelAnchor + FVoxelSceneObjectRegistry::Rotate(Part.Offset, Yaw) : Part.Offset);
	}
	if (InData.SupportMode == EVoxelSceneObjectSupportMode::EveryFloorCell && FloorCells.IsEmpty())
		return ESceneObjectSupportQuery::Invalid;
	const FVector CellSize = FloorCells.IsEmpty() ? FVector::OneVector :
		(InOutRecord.bVoxelGrid ? FVector(Size) : GridBounds.GetSize() / FVector(InData.Dimensions));
	auto GetCellBounds = [&](const FIntVector& Cell)
	{
		return InOutRecord.bVoxelGrid ? FVector(Cell) * CellSize : GridBounds.Min + FVector(Cell - MinimumOffset) * CellSize;
	};
	auto ToCellSpace = [&](const FVector& Point)
	{
		return InOutRecord.bVoxelGrid ? Point : InOutRecord.Transform.InverseTransformPosition(Point);
	};
	TArray<FSceneObjectSupportContact> Contacts;
	bool bFloor = false;
	bool bBack = false;
	bool bCeiling = false;
	const FVector BackDirection = InOutRecord.Transform.TransformVectorNoScale(FVector(InData.BackSupportDirection)).GetSafeNormal();
	for (const FSceneObjectCollisionBox& Box : Boxes)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (int32 Side = 0; Side < 2; ++Side)
			{
				FVector LocalNormal = FVector::ZeroVector;
				LocalNormal[Axis] = Side ? 1.0 : -1.0;
				const FVector Normal = Box.Transform.TransformVectorNoScale(LocalNormal / Box.Transform.GetScale3D()).GetSafeNormal();
				const bool bFloorFace = FVector::DotProduct(Normal, FVector::DownVector) > 0.7 && InData.UsesFloorAnchor();
				const bool bBackFace = !BackDirection.IsNearlyZero() && FVector::DotProduct(Normal, BackDirection) > 0.7 &&
					(InData.SupportMode == EVoxelSceneObjectSupportMode::BackWall || InData.SupportMode == EVoxelSceneObjectSupportMode::FloorAndBackWall);
				const bool bCeilingFace = FVector::DotProduct(Normal, FVector::UpVector) > 0.7 && InData.SupportMode == EVoxelSceneObjectSupportMode::Ceiling;
				if (!bFloorFace && !bBackFace && !bCeilingFace) continue;
				if (bFloorFace && !FloorCells.IsEmpty())
				{
					const int32 First = (Axis + 1) % 3;
					const int32 Second = (Axis + 2) % 3;
					TArray<FVector2D, TInlineAllocator<4>> Face;
					double FaceZ = 0.0;
					for (int32 Corner : {0, 1, 3, 2})
					{
						FVector Local;
						Local[Axis] = Side ? Box.Bounds.Max[Axis] : Box.Bounds.Min[Axis];
						Local[First] = Corner & 1 ? Box.Bounds.Max[First] : Box.Bounds.Min[First];
						Local[Second] = Corner & 2 ? Box.Bounds.Max[Second] : Box.Bounds.Min[Second];
						const FVector Point = ToCellSpace(Box.Transform.TransformPosition(Local));
						Face.Emplace(Point.X, Point.Y);
						FaceZ += Point.Z * 0.25;
					}
					for (auto& Entry : FloorCells)
					{
						const FVector CellMin = GetCellBounds(Entry.Key);
						if (!FMath::IsNearlyEqual(FaceZ, CellMin.Z, 0.1)) continue;
						const FVector2D Min(CellMin.X, CellMin.Y);
						TArray<FVector2D> Polygon = ClipToRectangle(Face, FBox2D(Min, Min + FVector2D(CellSize.X, CellSize.Y)));
						if (Polygon.Num() < 3) continue;
						CoverageBytes += Polygon.GetAllocatedSize() + 2 * sizeof(TArray<FVector2D>);
						if (CoverageBytes > MaxCoverageBytes) { OutError = TEXT("CapacityBlocked: SceneObject floor coverage"); return ESceneObjectSupportQuery::Invalid; }
						Entry.Value.Targets.Add(MoveTemp(Polygon));
					}
				}
				auto Append = [&](ESceneObjectSupportKind Kind, const FIntVector& Cell, const FGuid& ObjectId,
					const FGuid& PartId, const FSoftObjectPath& WorldComponent, const FVector& SurfaceNormal, TConstArrayView<FVector2D> Points)
				{
					if (Points.IsEmpty() || Contacts.Num() >= FSceneObjectRecordCodec::MaximumSupportContacts) return false;
					const int32 First = (Axis + 1) % 3;
					const int32 Second = (Axis + 2) % 3;
					TArray<FVector2D, TInlineAllocator<8>> WorldPoints;
					FVector Center = FVector::ZeroVector;
					for (const FVector2D& Point : Points)
					{
						FVector Local;
						Local[Axis] = Side ? Box.Bounds.Max[Axis] : Box.Bounds.Min[Axis];
						Local[First] = Point.X;
						Local[Second] = Point.Y;
						const FVector WorldPoint = Box.Transform.TransformPosition(Local);
						Center += WorldPoint;
						const FVector CellPoint = ToCellSpace(WorldPoint);
						WorldPoints.Emplace(CellPoint.X, CellPoint.Y);
					}
					Center /= Points.Num();
					FSceneObjectSupportContact& Contact = Contacts.AddDefaulted_GetRef();
					Contact.Kind = Kind;
					Contact.VoxelCell = Cell;
					Contact.ObjectId = ObjectId;
					Contact.PartId = PartId;
					Contact.WorldComponent = WorldComponent;
					Contact.bHasGeometry = true;
					Contact.LocalPoint = InOutRecord.Transform.InverseTransformPosition(Center);
					Contact.LocalNormal = (InOutRecord.Transform.InverseTransformVectorNoScale(SurfaceNormal) * InOutRecord.Transform.GetScale3D()).GetSafeNormal();
					bFloor |= bFloorFace;
					bBack |= bBackFace;
					bCeiling |= bCeilingFace;
					if (bFloorFace && !FloorCells.IsEmpty())
					{
						for (auto& Entry : FloorCells)
						{
							const FVector CellMin = GetCellBounds(Entry.Key);
							const FVector2D Min(CellMin.X, CellMin.Y);
							if (!FMath::IsNearlyEqual(ToCellSpace(Center).Z, CellMin.Z, 0.1)) continue;
							TArray<FVector2D> Clipped = ClipToRectangle(WorldPoints, FBox2D(Min, Min + FVector2D(CellSize.X, CellSize.Y)));
							if (Clipped.Num() < 3) continue;
							CoverageBytes += Clipped.GetAllocatedSize() + 2 * sizeof(TArray<FVector2D>);
							if (CoverageBytes > MaxCoverageBytes) { OutError = TEXT("CapacityBlocked: SceneObject floor coverage"); return false; }
							Entry.Value.Contacts.Add(MoveTemp(Clipped));
						}
					}
					return true;
				};
				if (InOutRecord.bVoxelGrid)
				{
					FSceneObjectTerrainContactResults Terrain;
					const ESceneObjectSupportQuery Status = CollectTerrainFace(*Voxels, Box.Bounds, Box.Transform, Axis, Side != 0,
						0.1, *InReadBlock, Terrain, InGatherCustom, &OutError);
					if (Status != ESceneObjectSupportQuery::Ready) return Status;
					for (const FSceneObjectTerrainContactGeometry& Contact : Terrain.Contacts)
						if (!Append(ESceneObjectSupportKind::Voxel, Contact.Cell, {}, {}, {}, Contact.Normal, Contact.Points))
						{ if (OutError.IsEmpty()) OutError = TEXT("SceneObject.TooManySupportContacts"); return ESceneObjectSupportQuery::Invalid; }
				}
				FSceneObjectActorContactResults Actors;
				const ESceneObjectSupportQuery Status = CollectActorFace(InWorld, Box.Bounds, Box.Transform, Axis, Side != 0, 0.1, InIgnoredActor, Actors, &OutError, InReplacedActors);
				if (Status != ESceneObjectSupportQuery::Ready) return Status;
				for (const FSceneObjectActorContactGeometry& Contact : Actors.Contacts)
					if (!Append(Contact.ObjectId.IsValid() ? ESceneObjectSupportKind::SceneObject : ESceneObjectSupportKind::World,
						{}, Contact.ObjectId, Contact.PartId, Contact.WorldComponent, Contact.Normal, Contact.Points))
					{ if (OutError.IsEmpty()) OutError = TEXT("SceneObject.TooManySupportContacts"); return ESceneObjectSupportQuery::Invalid; }
				for (const FSceneObjectCandidateSupport& Candidate : InCandidates)
				{
					if (Candidate.ObjectId == InOutRecord.Id) continue;
					TArray<TArray<FVector2D>> Polygons;
					ClipBoxFaces(Candidate.Box.Bounds, Candidate.Box.Transform, Box.Bounds, Box.Transform, Axis, Side != 0, 0.1, Polygons);
					for (const TArray<FVector2D>& Polygon : Polygons)
						if (!Append(ESceneObjectSupportKind::SceneObject, {}, Candidate.ObjectId, Candidate.Box.PartId, {}, -Normal, Polygon))
						{ if (OutError.IsEmpty()) OutError = TEXT("SceneObject.TooManySupportContacts"); return ESceneObjectSupportQuery::Invalid; }
				}
			}
		}
	}
	bool bSupported = false;
	bool bEveryFloor = true;
	for (const auto& Entry : FloorCells)
	{
		double TargetArea = 0.0;
		double ContactArea = 0.0;
		if (!UnionArea(Entry.Value.Targets, TargetArea, OutError) || !UnionArea(Entry.Value.Contacts, ContactArea, OutError))
			return ESceneObjectSupportQuery::Invalid;
		bEveryFloor &= TargetArea > UE_SMALL_NUMBER && ContactArea + FMath::Max(0.01, TargetArea * 1.e-5) >= TargetArea;
	}
	switch (InData.SupportMode)
	{
		case EVoxelSceneObjectSupportMode::AnyFloor: bSupported = bFloor; break;
		case EVoxelSceneObjectSupportMode::EveryFloorCell:
			bSupported = bFloor && bEveryFloor; break;
		case EVoxelSceneObjectSupportMode::BackWall: bSupported = bBack; break;
		case EVoxelSceneObjectSupportMode::Ceiling: bSupported = bCeiling; break;
		case EVoxelSceneObjectSupportMode::FloorAndBackWall: bSupported = bFloor && bBack; break;
		default: break;
	}
	if (!bSupported) { OutError = TEXT("SceneObject.InsufficientSupport"); return ESceneObjectSupportQuery::Invalid; }
	InOutRecord.Supports = MoveTemp(Contacts);
	return ESceneObjectSupportQuery::Ready;
}

ESceneObjectSupportQuery FSceneObjectSupportGeometry::CollectActorFace(const UWorld& InWorld, const FBox& InBounds,
	const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance,
	const AActor* InIgnoredActor, FSceneObjectActorContactResults& OutResults, FString* OutError,
	const TSet<FGuid>* InReplacedActors)
{
	OutResults.Contacts.Empty();
	if (!InBounds.IsValid || !InTransform.IsValid() || InAxis < 0 || InAxis > 2 || InTolerance < 0.0 ||
		InTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER) return ESceneObjectSupportQuery::Invalid;
	constexpr uint64 ScratchBytes = 4096;
	constexpr uint64 MaximumWorkspaceBytes = 8 * 1024 * 1024;
	uint64 PointBytes = 0;
	uint64 TriangleScratch = 0;
	auto AddContact = [&](const FGuid& ObjectId, const FGuid& PartId, const FSoftObjectPath& WorldComponent,
		const FVector& Normal, TArray<FVector2D>&& Points)
	{
		const int32 Count = OutResults.Contacts.Num() + 1;
		const int32 Capacity = Count > OutResults.Contacts.Max() ? FMath::Max(Count, OutResults.Contacts.Max() * 2) : OutResults.Contacts.Max();
		const uint64 NextPointBytes = PointBytes + Points.GetAllocatedSize();
		const uint64 Required = ScratchBytes + TriangleScratch + VoxelBoundedAllocation::ArrayBytes<FSceneObjectActorContactGeometry>(Capacity) +
			NextPointBytes + (Count > OutResults.Contacts.Max() ? OutResults.Contacts.GetAllocatedSize() : 0);
		if (Required > MaximumWorkspaceBytes)
		{
			if (OutError) *OutError = TEXT("CapacityBlocked: SceneObject actor contact results");
			return false;
		}
		if (Count > OutResults.Contacts.Max()) OutResults.Contacts.Reserve(Capacity);
		OutResults.Contacts.Add({ObjectId, PartId, WorldComponent, Normal, MoveTemp(Points)});
		PointBytes = NextPointBytes;
		return true;
	};
	FVector Center = InBounds.GetCenter();
	Center[InAxis] = bInMaximum ? InBounds.Max[InAxis] : InBounds.Min[InAxis];
	FVector Extent = InBounds.GetExtent() * InTransform.GetScale3D().GetAbs();
	Extent[InAxis] = FMath::Max(InTolerance, 0.01);
	Extent += FVector(InTolerance);
	FVector LocalNormal = FVector::ZeroVector;
	LocalNormal[InAxis] = bInMaximum ? 1.0 : -1.0;
	const FVector TargetNormal = InTransform.TransformVectorNoScale(LocalNormal / InTransform.GetScale3D()).GetSafeNormal();
	FCollisionObjectQueryParams Types;
	Types.AddObjectTypesToQuery(ECC_WorldStatic);
	Types.AddObjectTypesToQuery(ECC_WorldDynamic);
	FCollisionQueryParams Query(SCENE_QUERY_STAT(SceneObjectSupportFace), false, InIgnoredActor);
	TArray<FOverlapResult> Overlaps;
	InWorld.OverlapMultiByObjectType(Overlaps, InTransform.TransformPosition(Center), InTransform.GetRotation(),
		Types, FCollisionShape::MakeBox(Extent), Query);
	TSet<const UPrimitiveComponent*> Visited;
	for (const FOverlapResult& Overlap : Overlaps)
	{
		const ASceneObjectActor* Actor = Cast<ASceneObjectActor>(Overlap.GetActor());
		const UVoxelCollisionComponent* VoxelCollision = Cast<UVoxelCollisionComponent>(Overlap.GetComponent());
		if (VoxelCollision && VoxelCollision->IsTerrainCollision()) continue;
		if (Actor && InReplacedActors && InReplacedActors->Contains(ISceneActorInterface::Execute_GetActorID(Actor))) continue;
		const UStaticMeshComponent* Component = Cast<UStaticMeshComponent>(Overlap.GetComponent());
		if (!Component)
		{
			if (Overlap.GetComponent() && Overlap.GetComponent()->GetCollisionResponseToChannel(ECC_Visibility) == ECR_Block)
			{
				if (OutError) *OutError = TEXT("SceneObject.UnsupportedWorldCollision");
				return ESceneObjectSupportQuery::Invalid;
			}
			continue;
		}
		if (Component->GetCollisionResponseToChannel(ECC_Visibility) != ECR_Block || Visited.Contains(Component)) continue;
		Visited.Add(Component);
		const FGuid ObjectId = Actor ? ISceneActorInterface::Execute_GetActorID(Actor) : FGuid();
		FGuid PartId;
		FString ComponentPath = Component->GetPathName();
		for (FString Unprefixed = UWorld::RemovePIEPrefix(ComponentPath); Unprefixed != ComponentPath;
			Unprefixed = UWorld::RemovePIEPrefix(ComponentPath)) ComponentPath = MoveTemp(Unprefixed);
		const FSoftObjectPath WorldComponent = Actor ? FSoftObjectPath() : FSoftObjectPath(ComponentPath);
		const UStaticMesh* Mesh = Component->GetStaticMesh();
		const UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
		if ((Actor && (!ObjectId.IsValid() || !Actor->GetSceneObjectPartId(Component, PartId))) ||
			(!Actor && (Component->GetMobility() != EComponentMobility::Static || !WorldComponent.IsValid())) || !Body)
		{
			if (OutError) *OutError = TEXT("SceneObject.UnsupportedDynamicSupport");
			return ESceneObjectSupportQuery::Invalid;
		}
		if (Body->GetCollisionTraceFlag() == CTF_UseComplexAsSimple)
		{
			if (Body->TriMeshGeometries.IsEmpty()) return ESceneObjectSupportQuery::Invalid;
			FBox WorldBounds(ForceInit);
			for (int32 Corner = 0; Corner < 8; ++Corner)
			{
				const FVector Local = Center + FVector((Corner & 1) ? Extent.X : -Extent.X,
					(Corner & 2) ? Extent.Y : -Extent.Y, (Corner & 4) ? Extent.Z : -Extent.Z) / InTransform.GetScale3D().GetAbs();
				WorldBounds += InTransform.TransformPosition(Local);
			}
			FBox ComponentBounds(ForceInit);
			for (int32 Corner = 0; Corner < 8; ++Corner)
				ComponentBounds += Component->GetComponentTransform().InverseTransformPosition(FVector(
					(Corner & 1) ? WorldBounds.Max.X : WorldBounds.Min.X,
					(Corner & 2) ? WorldBounds.Max.Y : WorldBounds.Min.Y,
					(Corner & 4) ? WorldBounds.Max.Z : WorldBounds.Min.Z));
			const Chaos::FAABB3 QueryBounds(Chaos::FVec3(ComponentBounds.Min), Chaos::FVec3(ComponentBounds.Max));
			for (const auto& MeshGeometry : Body->TriMeshGeometries)
			{
				if (!MeshGeometry) return ESceneObjectSupportQuery::Invalid;
				const int32 TriangleCount = MeshGeometry->Elements().GetNumTriangles();
				if (TriangleCount > MAX_int32 / 2) return ESceneObjectSupportQuery::Invalid;
				TriangleScratch = VoxelBoundedAllocation::ArrayBytes<int32>(TriangleCount * 2);
				if (ScratchBytes + TriangleScratch +
					VoxelBoundedAllocation::ArrayBytes<FSceneObjectActorContactGeometry>(OutResults.Contacts.Max()) + PointBytes > MaximumWorkspaceBytes)
				{
					if (OutError) *OutError = TEXT("CapacityBlocked: SceneObject collision triangles");
					return ESceneObjectSupportQuery::Invalid;
				}
				bool bContactCapacity = true;
				MeshGeometry->VisitTriangles(QueryBounds, Chaos::FRigidTransform3::Identity,
					[&](const Chaos::FTriangle& Triangle, int32, int32, int32, int32)
					{
						if (!bContactCapacity) return;
						const FVector Vertices[] = {Component->GetComponentTransform().TransformPosition(FVector(Triangle[0])),
							Component->GetComponentTransform().TransformPosition(FVector(Triangle[1])),
							Component->GetComponentTransform().TransformPosition(FVector(Triangle[2]))};
						FVector Normal = FVector::CrossProduct(Vertices[1] - Vertices[0], Vertices[2] - Vertices[0]).GetSafeNormal();
						const double Facing = FVector::DotProduct(Normal, TargetNormal);
						if (FMath::Abs(Facing) <= UE_SMALL_NUMBER) return;
						if (Facing > 0.0) Normal = -Normal;
						TArray<FVector2D> Points = ClipFace(MakeArrayView(Vertices), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
						if (Points.Num() < 3) Points = IntersectFace(MakeArrayView(Vertices), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
						if (!Points.IsEmpty()) bContactCapacity = AddContact(ObjectId, PartId, WorldComponent, Normal, MoveTemp(Points));
					});
				if (!bContactCapacity) return ESceneObjectSupportQuery::Invalid;
				TriangleScratch = 0;
			}
			continue;
		}
		if (Body->AggGeom.GetElementCount() != Body->AggGeom.BoxElems.Num())
		{
			if (OutError) *OutError = TEXT("SceneObject.UnsupportedSimpleCollision");
			return ESceneObjectSupportQuery::Invalid;
		}
		for (const FKBoxElem& Element : Body->AggGeom.BoxElems)
		{
			const FVector BoxExtent(Element.X * 0.5, Element.Y * 0.5, Element.Z * 0.5);
			const FTransform BoxTransform = FTransform(Element.Rotation, Element.Center) * Component->GetComponentTransform();
			TArray<TArray<FVector2D>> Polygons;
			ClipBoxFaces(FBox(-BoxExtent, BoxExtent), BoxTransform, InBounds, InTransform, InAxis, bInMaximum, InTolerance, Polygons);
			for (TArray<FVector2D>& Polygon : Polygons)
				if (!AddContact(ObjectId, PartId, WorldComponent, -TargetNormal, MoveTemp(Polygon))) return ESceneObjectSupportQuery::Invalid;
		}
	}
	return ESceneObjectSupportQuery::Ready;
}

ESceneObjectSupportQuery FSceneObjectSupportGeometry::CollectTerrainFace(const UVoxelModule& InVoxels, const FBox& InBounds,
	const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance,
	TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InReadBlock, FSceneObjectTerrainContactResults& OutResults,
	const FVoxelCustomSourceGather* InGatherCustom, FString* OutError)
{
	OutResults.Contacts.Empty();
	OutResults.Lease.Reset();
	const auto Registry = InVoxels.GetRegistry();
	const auto Shapes = InVoxels.GetShapes();
	const double Size = InVoxels.BlockSize();
	if (!Registry || !Shapes || Size <= 0.0 || !FMath::IsFinite(Size) || !InBounds.IsValid || !InTransform.IsValid() ||
		InAxis < 0 || InAxis > 2 || InTolerance < 0.0 || InTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER)
		return ESceneObjectSupportQuery::Invalid;
	const FVoxelWorldRuntime* ResourceRuntime = InVoxels.GetRuntime();
	if (!ResourceRuntime) return ESceneObjectSupportQuery::Invalid;
	const TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources = ResourceRuntime->GetTerrainResources();
	constexpr uint64 ScratchBytes = 4096;
	if (!Resources->Acquire(Resources->GetControlConsumer(), EVoxelTerrainResourcePool::Working, ScratchBytes, OutResults.Lease))
	{
		if (OutError) *OutError = TEXT("CapacityBlocked: SceneObject contact workspace");
		return ESceneObjectSupportQuery::Invalid;
	}
	uint64 PointBytes = 0;
	auto AddContact = [&](const FIntVector& Cell, const FVector& Normal, TArray<FVector2D>&& Points)
	{
		const int32 Count = OutResults.Contacts.Num() + 1;
		const int32 Capacity = Count > OutResults.Contacts.Max() ? FMath::Max(Count, OutResults.Contacts.Max() * 2) : OutResults.Contacts.Max();
		const uint64 NextPointBytes = PointBytes + Points.GetAllocatedSize();
		const uint64 Required = ScratchBytes + VoxelBoundedAllocation::ArrayBytes<FSceneObjectTerrainContactGeometry>(Capacity) + NextPointBytes +
			(Count > OutResults.Contacts.Max() ? OutResults.Contacts.GetAllocatedSize() : 0);
		if (!OutResults.Lease->Resize(Required))
		{
			if (OutError) *OutError = TEXT("CapacityBlocked: SceneObject contact results");
			return false;
		}
		if (Count > OutResults.Contacts.Max()) OutResults.Contacts.Reserve(Capacity);
		OutResults.Contacts.Add({Cell, Normal, MoveTemp(Points)});
		PointBytes = NextPointBytes;
		return true;
	};
	const int32 First = (InAxis + 1) % 3;
	const int32 Second = (InAxis + 2) % 3;
	FBox FaceBounds(ForceInit);
	for (int32 Corner = 0; Corner < 4; ++Corner)
	{
		FVector Point;
		Point[InAxis] = bInMaximum ? InBounds.Max[InAxis] : InBounds.Min[InAxis];
		Point[First] = (Corner & 1) ? InBounds.Max[First] : InBounds.Min[First];
		Point[Second] = (Corner & 2) ? InBounds.Max[Second] : InBounds.Min[Second];
		FaceBounds += InTransform.TransformPosition(Point);
	}
	FaceBounds = FaceBounds.ExpandBy(InTolerance);
	FIntVector Min;
	FIntVector Max;
	if (!VoxelCoord::FromWorld(FaceBounds.Min, Size, Min) || !VoxelCoord::FromWorld(FaceBounds.Max, Size, Max))
		return ESceneObjectSupportQuery::Invalid;
	FVoxelCustomSourceResults CustomSources;
	if (Registry->CustomModelBoundsCm.IsValid)
	{
		FString Error;
		const FVoxelWorldRuntime* Runtime = InVoxels.GetRuntime();
		const EVoxelCustomSourceQuery Status = InGatherCustom ? (*InGatherCustom)(FaceBounds, CustomSources, Error) :
			Runtime ? Runtime->GatherCustomSources(FaceBounds, Size, {}, nullptr, CustomSources, Error) : EVoxelCustomSourceQuery::Invalid;
		if (Status != EVoxelCustomSourceQuery::Ready && OutError) *OutError = Error;
		if (Status == EVoxelCustomSourceQuery::NeedsData) return ESceneObjectSupportQuery::NeedsData;
		if (Status != EVoxelCustomSourceQuery::Ready) return ESceneObjectSupportQuery::Invalid;
	}
	FVector TargetAxis = FVector::ZeroVector;
	TargetAxis[InAxis] = bInMaximum ? 1.0 : -1.0;
	const FVector TargetNormal = InTransform.TransformVectorNoScale(TargetAxis / InTransform.GetScale3D()).GetSafeNormal();
	auto CollectCell = [&](const FIntVector& Cell)
	{
		FVoxelBlockState State;
		if (!InReadBlock(Cell, State)) return ESceneObjectSupportQuery::NeedsData;
		if (State.IsAir()) return ESceneObjectSupportQuery::Ready;
		const FVoxelRuntimeDefinition* Definition = Registry->Find(State.TypeId);
		if (!Definition) return ESceneObjectSupportQuery::Invalid;
		if (!Definition->bSolid) return ESceneObjectSupportQuery::Ready;
		if (Definition->Shape == EVoxelShapeKind::Custom)
		{
			const FVector WorldOrigin = FVector(Cell) * Size + FVector(Size * 0.5, Size * 0.5, 0.0);
			if (Definition->ModelBoundsCm.IsValid && !FBox(WorldOrigin + Definition->ModelBoundsCm.Min,
				WorldOrigin + Definition->ModelBoundsCm.Max).Intersect(FaceBounds)) return ESceneObjectSupportQuery::Ready;
			const FVector Origin = FVector(Cell) * Size + FVector(Size * 0.5, Size * 0.5, 0.0) + Definition->ModelOffsetCm;
			for (const FVoxelBakedModelSection& Section : Definition->BakedModel)
			{
				if (Section.Indices.Num() % 3 != 0) return ESceneObjectSupportQuery::Invalid;
				for (int32 Index = 0; Index + 2 < Section.Indices.Num(); Index += 3)
				{
					const int32 A = Section.Indices[Index];
					const int32 B = Section.Indices[Index + 1];
					const int32 C = Section.Indices[Index + 2];
					if (!Section.PositionsCm.IsValidIndex(A) || !Section.PositionsCm.IsValidIndex(B) || !Section.PositionsCm.IsValidIndex(C))
						return ESceneObjectSupportQuery::Invalid;
					const FVector Triangle[] = {Origin + Section.PositionsCm[A], Origin + Section.PositionsCm[B], Origin + Section.PositionsCm[C]};
					FVector Normal = FVector::CrossProduct(Triangle[1] - Triangle[0], Triangle[2] - Triangle[0]).GetSafeNormal();
					const double Facing = FVector::DotProduct(Normal, TargetNormal);
					if (FMath::Abs(Facing) <= UE_SMALL_NUMBER) continue;
					if (Facing > 0.0) Normal = -Normal;
					TArray<FVector2D> Points = ClipFace(MakeArrayView(Triangle), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
					if (Points.Num() < 3) Points = IntersectFace(MakeArrayView(Triangle), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
					if (!Points.IsEmpty() && !AddContact(Cell, Normal, MoveTemp(Points))) return ESceneObjectSupportQuery::Invalid;
				}
			}
			return ESceneObjectSupportQuery::Ready;
		}
		const FVoxelResolvedShape* Shape = Definition->FindShape(*Shapes, State.State);
		if (!Shape) return ESceneObjectSupportQuery::Invalid;
		const bool bFullCube = Shape->CollisionBoxes.Num() == 1 && Shape->CollisionBoxes[0].Min == FVector::ZeroVector &&
			Shape->CollisionBoxes[0].Max == FVector::OneVector;
		const bool bSloped = Shape->Quads.ContainsByPredicate([](const FVoxelShapeQuad& Quad)
		{
			for (int32 Axis = 0; Axis < 3; ++Axis)
				if (FMath::IsNearlyEqual(Quad.Vertices[0][Axis], Quad.Vertices[1][Axis]) &&
					FMath::IsNearlyEqual(Quad.Vertices[0][Axis], Quad.Vertices[2][Axis]) &&
					FMath::IsNearlyEqual(Quad.Vertices[0][Axis], Quad.Vertices[3][Axis])) return false;
			return true;
		});
		if (!bFullCube && bSloped && Shape->CollisionBoxes == Shape->SelectionBoxes)
		{
			for (const FVoxelShapeQuad& Quad : Shape->Quads)
			{
				const FVector Normal = FVector::CrossProduct(Quad.Vertices[1] - Quad.Vertices[0], Quad.Vertices[2] - Quad.Vertices[0]).GetSafeNormal();
				if (FVector::DotProduct(Normal, TargetNormal) >= -UE_SMALL_NUMBER) continue;
				FVector Vertices[4];
				for (int32 Index = 0; Index < 4; ++Index) Vertices[Index] = (FVector(Cell) + Quad.Vertices[Index]) * Size;
				TArray<FVector2D> Points = ClipFace(MakeArrayView(Vertices), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
				if (Points.Num() < 3) Points = IntersectFace(MakeArrayView(Vertices), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
				if (!Points.IsEmpty() && !AddContact(Cell, Normal, MoveTemp(Points))) return ESceneObjectSupportQuery::Invalid;
			}
			return ESceneObjectSupportQuery::Ready;
		}
		const FTransform CellTransform(FQuat::Identity, FVector(Cell) * Size, FVector(Size));
		for (const FBox& Box : Shape->CollisionBoxes)
		{
			TArray<TArray<FVector2D>> Polygons;
			ClipBoxFaces(Box, CellTransform, InBounds, InTransform, InAxis, bInMaximum, InTolerance, Polygons);
			for (TArray<FVector2D>& Polygon : Polygons)
				if (!AddContact(Cell, -TargetNormal, MoveTemp(Polygon))) return ESceneObjectSupportQuery::Invalid;
		}
		return ESceneObjectSupportQuery::Ready;
	};
	for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
		for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
			for (int32 X = Min.X; X <= Max.X; ++X)
			{
				const ESceneObjectSupportQuery Status = CollectCell(FIntVector(X, Y, Z));
				if (Status != ESceneObjectSupportQuery::Ready) return Status;
			}
	for (const FIntVector& Cell : CustomSources.Sources)
	{
		if (Cell.X >= Min.X && Cell.X <= Max.X && Cell.Y >= Min.Y && Cell.Y <= Max.Y && Cell.Z >= Min.Z && Cell.Z <= Max.Z) continue;
		const ESceneObjectSupportQuery Status = CollectCell(Cell);
		if (Status != ESceneObjectSupportQuery::Ready) return Status;
	}
	return ESceneObjectSupportQuery::Ready;
}

void FSceneObjectSupportGeometry::ClipBoxFaces(const FBox& InSupportBounds, const FTransform& InSupportTransform,
	const FBox& InBounds, const FTransform& InTransform, int32 InAxis, bool bInMaximum,
	double InTolerance, TArray<TArray<FVector2D>>& OutPolygons)
{
	if (!InSupportBounds.IsValid || !InSupportTransform.IsValid() || InAxis < 0 || InAxis > 2 ||
		InSupportTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER ||
		InTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER) return;
	FVector Axis = FVector::ZeroVector;
	Axis[InAxis] = bInMaximum ? 1.0 : -1.0;
	const FVector TargetNormal = InTransform.TransformVectorNoScale(Axis / InTransform.GetScale3D()).GetSafeNormal();
	for (int32 SourceAxis = 0; SourceAxis < 3; ++SourceAxis)
	{
		const int32 First = (SourceAxis + 1) % 3;
		const int32 Second = (SourceAxis + 2) % 3;
		for (int32 Side = 0; Side < 2; ++Side)
		{
			FVector SourceNormal = FVector::ZeroVector;
			SourceNormal[SourceAxis] = Side ? 1.0 : -1.0;
			SourceNormal = InSupportTransform.TransformVectorNoScale(SourceNormal / InSupportTransform.GetScale3D()).GetSafeNormal();
			if (FVector::DotProduct(TargetNormal, SourceNormal) > -0.999999) continue;
			FVector Vertices[4];
			for (int32 Corner = 0; Corner < 4; ++Corner)
			{
				FVector Local;
				Local[SourceAxis] = Side ? InSupportBounds.Max[SourceAxis] : InSupportBounds.Min[SourceAxis];
				Local[First] = (Corner == 1 || Corner == 2) ? InSupportBounds.Max[First] : InSupportBounds.Min[First];
				Local[Second] = Corner >= 2 ? InSupportBounds.Max[Second] : InSupportBounds.Min[Second];
				Vertices[Corner] = InSupportTransform.TransformPosition(Local);
			}
			TArray<FVector2D> Polygon = ClipFace(MakeArrayView(Vertices), InBounds, InTransform, InAxis, bInMaximum, InTolerance);
			if (Polygon.Num() >= 3) OutPolygons.Add(MoveTemp(Polygon));
		}
	}
}

TArray<FVector2D> FSceneObjectSupportGeometry::IntersectFace(TConstArrayView<FVector> InSurface, const FBox& InBounds,
	const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance)
{
	if (InSurface.Num() < 3 || !InBounds.IsValid || InAxis < 0 || InAxis > 2 || !InTransform.IsValid() ||
		InTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER || InTolerance < 0.0) return {};
	const int32 First = (InAxis + 1) % 3;
	const int32 Second = (InAxis + 2) % 3;
	const double Plane = bInMaximum ? InBounds.Max[InAxis] : InBounds.Min[InAxis];
	const double Tolerance = InTolerance / FMath::Abs(InTransform.GetScale3D()[InAxis]);
	TArray<FVector> Vertices;
	for (const FVector& Vertex : InSurface)
	{
		const FVector Local = InTransform.InverseTransformPosition(Vertex);
		if (Local.ContainsNaN()) return {};
		Vertices.Add(Local);
	}
	TArray<FVector2D> Hits;
	auto AddHit = [&](const FVector& Point)
	{
		const FVector2D Projected(Point[First], Point[Second]);
		if (!Hits.ContainsByPredicate([&](const FVector2D& Hit) { return Hit.Equals(Projected, UE_SMALL_NUMBER); })) Hits.Add(Projected);
	};
	for (int32 Index = 0; Index < Vertices.Num(); ++Index)
	{
		const FVector& A = Vertices[Index];
		const FVector& B = Vertices[(Index + 1) % Vertices.Num()];
		const double DA = A[InAxis] - Plane;
		const double DB = B[InAxis] - Plane;
		if (FMath::Abs(DA) <= Tolerance) AddHit(A);
		if ((DA < -Tolerance && DB > Tolerance) || (DA > Tolerance && DB < -Tolerance))
			AddHit(FMath::Lerp(A, B, DA / (DA - DB)));
	}
	if (Hits.IsEmpty()) return {};
	// A coplanar surface must use ClipFace; this function represents only a point or segment.
	if (Hits.Num() > 2) return {};
	const FVector2D Min(InBounds.Min[First], InBounds.Min[Second]);
	const FVector2D Max(InBounds.Max[First], InBounds.Max[Second]);
	if (Hits.Num() == 1)
		return Hits[0].X >= Min.X && Hits[0].X <= Max.X && Hits[0].Y >= Min.Y && Hits[0].Y <= Max.Y ? Hits : TArray<FVector2D>();
	const FVector2D Delta = Hits[1] - Hits[0];
	double Start = 0.0;
	double End = 1.0;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		if (FMath::IsNearlyZero(Delta[Axis]))
		{
			if (Hits[0][Axis] < Min[Axis] || Hits[0][Axis] > Max[Axis]) return {};
			continue;
		}
		double A = (Min[Axis] - Hits[0][Axis]) / Delta[Axis];
		double B = (Max[Axis] - Hits[0][Axis]) / Delta[Axis];
		if (A > B) Swap(A, B);
		Start = FMath::Max(Start, A);
		End = FMath::Min(End, B);
		if (Start > End) return {};
	}
	const FVector2D Origin = Hits[0];
	Hits[0] = Origin + Delta * Start;
	Hits[1] = Origin + Delta * End;
	if (Hits[0].Equals(Hits[1], UE_SMALL_NUMBER)) Hits.Pop();
	return Hits;
}

TArray<FVector2D> FSceneObjectSupportGeometry::ClipFace(TConstArrayView<FVector> InSurface, const FBox& InBounds,
	const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance)
{
	if (InSurface.Num() < 3 || !InBounds.IsValid || InAxis < 0 || InAxis > 2 ||
		!InTransform.IsValid() || InTransform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER || InTolerance < 0.0) return {};
	const int32 First = (InAxis + 1) % 3;
	const int32 Second = (InAxis + 2) % 3;
	const double Plane = bInMaximum ? InBounds.Max[InAxis] : InBounds.Min[InAxis];
	const double WorldScale = FMath::Abs(InTransform.GetScale3D()[InAxis]);
	TArray<FVector2D> Surface;
	for (const FVector& Vertex : InSurface)
	{
		const FVector Local = InTransform.InverseTransformPosition(Vertex);
		if (Local.ContainsNaN() || FMath::Abs(Local[InAxis] - Plane) * WorldScale > InTolerance) return {};
		Surface.Emplace(Local[First], Local[Second]);
	}
	return ClipToRectangle(Surface, FBox2D(FVector2D(InBounds.Min[First], InBounds.Min[Second]),
		FVector2D(InBounds.Max[First], InBounds.Max[Second])));
}

TArray<FVector2D> FSceneObjectSupportGeometry::ClipToRectangle(TConstArrayView<FVector2D> InPolygon, const FBox2D& InRectangle)
{
	TArray<FVector2D> Polygon;
	Polygon.Append(InPolygon.GetData(), InPolygon.Num());
	if (!InRectangle.bIsValid) return {};
	for (int32 Boundary = 0; Boundary < 4 && !Polygon.IsEmpty(); ++Boundary)
	{
		const int32 Axis = Boundary / 2;
		const bool bMinimum = (Boundary % 2) == 0;
		const double Limit = bMinimum ? InRectangle.Min[Axis] : InRectangle.Max[Axis];
		auto Inside = [&](const FVector2D& Point) { return bMinimum ? Point[Axis] >= Limit : Point[Axis] <= Limit; };
		TArray<FVector2D> Result;
		FVector2D Previous = Polygon.Last();
		bool bPreviousInside = Inside(Previous);
		for (const FVector2D& Current : Polygon)
		{
			const bool bCurrentInside = Inside(Current);
			if (bCurrentInside != bPreviousInside)
			{
				const double Alpha = (Limit - Previous[Axis]) / (Current[Axis] - Previous[Axis]);
				Result.Add(FMath::Lerp(Previous, Current, Alpha));
			}
			if (bCurrentInside) Result.Add(Current);
			Previous = Current;
			bPreviousInside = bCurrentInside;
		}
		Polygon = MoveTemp(Result);
	}
	return Polygon;
}

bool FSceneObjectSupportGeometry::TouchesRectangle(TConstArrayView<FVector2D> InPoints, const FBox2D& InRectangle)
{
	if (!InRectangle.bIsValid || InPoints.IsEmpty()) return false;
	if (InPoints.Num() >= 3) return !ClipToRectangle(InPoints, InRectangle).IsEmpty();
	if (InPoints.Num() == 1) return InRectangle.IsInsideOrOn(InPoints[0]);
	const FVector2D Delta = InPoints[1] - InPoints[0];
	double Start = 0.0;
	double End = 1.0;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		if (FMath::IsNearlyZero(Delta[Axis]))
		{
			if (InPoints[0][Axis] < InRectangle.Min[Axis] || InPoints[0][Axis] > InRectangle.Max[Axis]) return false;
			continue;
		}
		double A = (InRectangle.Min[Axis] - InPoints[0][Axis]) / Delta[Axis];
		double B = (InRectangle.Max[Axis] - InPoints[0][Axis]) / Delta[Axis];
		if (A > B) Swap(A, B);
		Start = FMath::Max(Start, A);
		End = FMath::Min(End, B);
		if (Start > End) return false;
	}
	return true;
}

bool FSceneObjectSupportGeometry::UnionArea(TConstArrayView<TArray<FVector2D>> InPolygons, double& OutArea, FString& OutError,
	uint64 InWorkspaceBytes)
{
	struct FEdge { FVector2D A; FVector2D B; };
	OutArea = 0.0;
	int64 VertexCount = 0;
	int32 LargestPolygon = 0;
	for (const TArray<FVector2D>& Polygon : InPolygons)
	{
		if (Polygon.Num() < 3) continue;
		VertexCount += Polygon.Num();
		LargestPolygon = FMath::Max(LargestPolygon, Polygon.Num());
	}
	if (VertexCount > MAX_int32) { OutError = TEXT("SceneObject.ContactWorkspaceTooLarge"); return false; }
	const uint64 EdgeBytes = VoxelBoundedAllocation::ArrayBytes<FEdge>(int32(VertexCount));
	const int32 MaximumIntervals = int32(VertexCount / 2);
	const uint64 IntervalBytes = VoxelBoundedAllocation::ArrayBytes<FVector2D>(MaximumIntervals) +
		VoxelBoundedAllocation::ArrayBytes<double>(LargestPolygon);
	if (EdgeBytes + IntervalBytes + VoxelBoundedAllocation::ArrayBytes<double>(int32(VertexCount)) > InWorkspaceBytes)
	{
		OutError = TEXT("CapacityBlocked: SceneObject contact union");
		return false;
	}
	TArray<FEdge> Edges;
	TArray<double> Breaks;
	Edges.Reserve(int32(VertexCount));
	Breaks.Reserve(int32(VertexCount));
	for (const TArray<FVector2D>& Polygon : InPolygons)
	{
		if (Polygon.Num() < 3) continue;
		for (int32 Index = 0; Index < Polygon.Num(); ++Index)
		{
			const FVector2D A = Polygon[Index];
			const FVector2D B = Polygon[(Index + 1) % Polygon.Num()];
			Breaks.Add(A.X);
			if (!FMath::IsNearlyEqual(A.X, B.X)) Edges.Add({A, B});
		}
	}
	auto VisitCrossings = [&](auto&& Visitor)
	{
		for (int32 First = 0; First < Edges.Num(); ++First)
		{
			const FEdge& A = Edges[First];
			const double SlopeA = (A.B.Y - A.A.Y) / (A.B.X - A.A.X);
			for (int32 Second = First + 1; Second < Edges.Num(); ++Second)
			{
				const FEdge& B = Edges[Second];
				const double SlopeB = (B.B.Y - B.A.Y) / (B.B.X - B.A.X);
				if (FMath::IsNearlyEqual(SlopeA, SlopeB)) continue;
				const double X = (B.A.Y - SlopeB * B.A.X - A.A.Y + SlopeA * A.A.X) / (SlopeA - SlopeB);
				if (X > FMath::Max(FMath::Min(A.A.X, A.B.X), FMath::Min(B.A.X, B.B.X)) &&
					X < FMath::Min(FMath::Max(A.A.X, A.B.X), FMath::Max(B.A.X, B.B.X))) Visitor(X);
			}
		}
	};
	int64 CrossingCount = 0;
	VisitCrossings([&](double) { ++CrossingCount; });
	const int64 TotalBreaks = VertexCount + CrossingCount;
	if (TotalBreaks > MAX_int32 || EdgeBytes + IntervalBytes + Breaks.GetAllocatedSize() +
		VoxelBoundedAllocation::ArrayBytes<double>(int32(TotalBreaks)) > InWorkspaceBytes)
	{
		OutError = TEXT("CapacityBlocked: SceneObject contact union");
		return false;
	}
	Breaks.Reserve(int32(TotalBreaks));
	VisitCrossings([&](double X) { Breaks.Add(X); });
	Breaks.Sort();
	auto CoveredLength = [&](double X)
	{
		TArray<FVector2D> Intervals;
		Intervals.Reserve(MaximumIntervals);
		for (const TArray<FVector2D>& Polygon : InPolygons)
		{
			if (Polygon.Num() < 3) continue;
			TArray<double> Intersections;
			Intersections.Reserve(Polygon.Num());
			for (int32 Index = 0; Index < Polygon.Num(); ++Index)
			{
				const FVector2D& A = Polygon[Index];
				const FVector2D& B = Polygon[(Index + 1) % Polygon.Num()];
				if (FMath::IsNearlyEqual(A.X, B.X) || X < FMath::Min(A.X, B.X) || X > FMath::Max(A.X, B.X)) continue;
				Intersections.Add(FMath::Lerp(A.Y, B.Y, (X - A.X) / (B.X - A.X)));
			}
			Intersections.Sort();
			for (int32 Index = 0; Index + 1 < Intersections.Num(); Index += 2)
				Intervals.Emplace(Intersections[Index], Intersections[Index + 1]);
		}
		Intervals.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
		double Length = 0.0;
		if (Intervals.IsEmpty()) return Length;
		double Start = Intervals[0].X;
		double End = Intervals[0].Y;
		for (int32 Index = 1; Index < Intervals.Num(); ++Index)
		{
			if (Intervals[Index].X > End) { Length += End - Start; Start = Intervals[Index].X; End = Intervals[Index].Y; }
			else End = FMath::Max(End, Intervals[Index].Y);
		}
		return Length + End - Start;
	};
	double Area = 0.0;
	for (int32 Index = 0; Index + 1 < Breaks.Num(); ++Index)
	{
		const double Width = Breaks[Index + 1] - Breaks[Index];
		if (Width > UE_SMALL_NUMBER) Area += Width * CoveredLength((Breaks[Index] + Breaks[Index + 1]) * 0.5);
	}
	OutArea = Area;
	return true;
}
