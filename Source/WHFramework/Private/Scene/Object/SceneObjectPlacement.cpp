#include "Scene/Object/SceneObjectPlacement.h"

#include "CollisionShape.h"
#include "Engine/World.h"
#include "Engine/OverlapResult.h"
#include "GameFramework/Actor.h"
#include "Scene/Actor/SceneActorInterface.h"
#include "Scene/Object/SceneObjectActor.h"
#include "Voxel/Interaction/VoxelRaycast.h"
#include "Voxel/Components/VoxelCollisionComponent.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/Geometry/VoxelShapeTypes.h"
#include "Voxel/VoxelModule.h"

namespace
{
	struct FPlacementBox
	{
		FVector Center;
		FVector Extent;
		FVector Axes[3];
	};

	bool MakePlacementBox(const FBox& Bounds, const FTransform& Transform, double Inset, FPlacementBox& OutBox)
	{
		if (!Bounds.IsValid || Bounds.Min.ContainsNaN() || Bounds.Max.ContainsNaN() ||
			Bounds.Min.X > Bounds.Max.X || Bounds.Min.Y > Bounds.Max.Y || Bounds.Min.Z > Bounds.Max.Z ||
			!Transform.IsValid() || Transform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER || !FMath::IsFinite(Inset) || Inset < 0.0)
		{
			return false;
		}
		OutBox.Center = Transform.TransformPosition(Bounds.GetCenter());
		const FVector Extent = Bounds.GetExtent() * Transform.GetScale3D().GetAbs();
		if (Extent.ContainsNaN() || Extent.GetMin() <= UE_SMALL_NUMBER) return false;
		// Preserve a positive query volume even for objects smaller than the contact tolerance.
		OutBox.Extent = FVector(
			Extent.X - FMath::Min(Inset, Extent.X * 0.1),
			Extent.Y - FMath::Min(Inset, Extent.Y * 0.1),
			Extent.Z - FMath::Min(Inset, Extent.Z * 0.1));
		OutBox.Axes[0] = Transform.GetRotation().GetAxisX();
		OutBox.Axes[1] = Transform.GetRotation().GetAxisY();
		OutBox.Axes[2] = Transform.GetRotation().GetAxisZ();
		return !OutBox.Center.ContainsNaN() && !OutBox.Extent.ContainsNaN();
	}

	bool TriangleOverlapsBox(const FVector& A, const FVector& B, const FVector& C, const FVector& Extent)
	{
		const FVector Edges[] = {B - A, C - B, A - C};
		const FVector Axes[] = {FVector::ForwardVector, FVector::RightVector, FVector::UpVector};
		auto Separates = [&](const FVector& Axis)
		{
			if (Axis.SizeSquared() <= UE_SMALL_NUMBER) return false;
			const double P0 = FVector::DotProduct(A, Axis);
			const double P1 = FVector::DotProduct(B, Axis);
			const double P2 = FVector::DotProduct(C, Axis);
			const double Radius = Extent.X * FMath::Abs(Axis.X) + Extent.Y * FMath::Abs(Axis.Y) + Extent.Z * FMath::Abs(Axis.Z);
			return FMath::Min3(P0, P1, P2) >= Radius || FMath::Max3(P0, P1, P2) <= -Radius;
		};
		for (const FVector& Axis : Axes)
		{
			if (Separates(Axis)) return false;
			for (const FVector& Edge : Edges)
			{
				if (Separates(FVector::CrossProduct(Axis, Edge))) return false;
			}
		}
		return !Separates(FVector::CrossProduct(Edges[0], Edges[1]));
	}

	bool IntersectsCollisionSurface(const FPlacementBox& Box, const FVoxelResolvedShape& Shape, const FIntVector& Cell, double Size)
	{
		const FVector Origin = FVector(Cell) * Size;
		auto ToBox = [&](const FVector& Vertex)
		{
			const FVector Delta = Origin + Vertex * Size - Box.Center;
			return FVector(FVector::DotProduct(Delta, Box.Axes[0]), FVector::DotProduct(Delta, Box.Axes[1]), FVector::DotProduct(Delta, Box.Axes[2]));
		};
		for (const FVoxelShapeQuad& Quad : Shape.Quads)
		{
			const FVector A = ToBox(Quad.Vertices[0]);
			const FVector B = ToBox(Quad.Vertices[1]);
			const FVector C = ToBox(Quad.Vertices[2]);
			const FVector D = ToBox(Quad.Vertices[3]);
			if (TriangleOverlapsBox(A, B, C, Box.Extent) || TriangleOverlapsBox(A, C, D, Box.Extent)) return true;
		}
		// A box entirely inside a closed collision surface does not cross any triangle.
		const FVector Start = (Box.Center - Origin) / Size;
		const FVector End = Start + FVector(3.0, 1.113, 1.737);
		TArray<FVector, TInlineAllocator<8>> Hits;
		Hits.Reserve(Shape.Quads.Num() * 2);
		for (const FVoxelShapeQuad& Quad : Shape.Quads)
		{
			for (int32 Triangle = 0; Triangle < 2; ++Triangle)
			{
				FVector Point;
				FVector Normal;
				if (FMath::SegmentTriangleIntersection(Start, End, Quad.Vertices[0], Quad.Vertices[Triangle ? 2 : 1],
					Quad.Vertices[Triangle ? 3 : 2], Point, Normal) &&
					!Hits.ContainsByPredicate([&Point](const FVector& Existing) { return Existing.Equals(Point, 1.e-7); }))
				{
					Hits.Add(Point);
				}
			}
		}
		return (Hits.Num() & 1) != 0;
	}
}

bool FSceneObjectPlacement::TraceSurface(const AActor& InSource, const FVector& InStart, const FVector& InDirection, double InDistance,
	const FBox& InLocalBounds, float InYaw, bool bInFloorAnchor, FTransform& OutTransform, FVector& OutPoint, FVector& OutNormal, double& OutGridSize, FIntVector& OutGridAnchor, FGuid* OutSupportObjectId, FGuid* OutSupportPartId, FSceneObjectSurfaceSource* OutSource)
{
	if (OutSupportObjectId) OutSupportObjectId->Invalidate();
	if (OutSupportPartId) OutSupportPartId->Invalidate();
	if (OutSource) *OutSource = {};
	UWorld* World = InSource.GetWorld();
	if (!World || InStart.ContainsNaN() || InDirection.ContainsNaN() || InDirection.IsNearlyZero() || !FMath::IsFinite(InDistance) || InDistance <= 0.0) return false;
	const FVector Direction = InDirection.GetSafeNormal();
	FCollisionQueryParams Query(SCENE_QUERY_STAT(SceneObjectPlacementTrace), false, &InSource);
	FHitResult Hit;
	const bool bPhysicalHit = World->LineTraceSingleByChannel(Hit, InStart, InStart + Direction * InDistance, ECC_Visibility, Query);
	const UVoxelModule* Voxels = UVoxelModule::GetPtr(World);
	const UVoxelCollisionComponent* VoxelCollision = bPhysicalHit ? Cast<UVoxelCollisionComponent>(Hit.GetComponent()) : nullptr;
	const bool bHitVoxelTerrain = VoxelCollision && VoxelCollision->IsTerrainCollision();
	if (Voxels && Voxels->IsReady())
	{
		const FVoxelTraceResult GridHit = Voxels->TraceCollision(InStart, Direction, bPhysicalHit ? FMath::Min(InDistance, Hit.Distance + 0.1) : InDistance);
		if (GridHit.Status == EVoxelTraceStatus::Hit &&
			(!bPhysicalHit || bHitVoxelTerrain || GridHit.Distance < Hit.Distance))
		{
			if (OutSource)
			{
				OutSource->bVoxelTerrain = true;
				OutSource->VoxelCell = GridHit.Index;
			}
			OutGridSize = Voxels->BlockSize();
			OutNormal = GridHit.Normal;
			// 仅在吸附点仍位于同一个实际表面时对齐；半格和台阶的面不一定覆盖单元中心。
			const FVector Center = (FVector(GridHit.Index) + FVector(0.5)) * OutGridSize;
			const FVector Snapped = GridHit.Point + FVector::VectorPlaneProject(Center - GridHit.Point, OutNormal);
			const double ProbeDistance = FMath::Max(OutGridSize * 0.001, 0.01);
			const FVoxelTraceResult SnappedHit = Voxels->TraceCollision(Snapped + OutNormal * ProbeDistance, -OutNormal, ProbeDistance * 2.0);
			OutPoint = SnappedHit.Status == EVoxelTraceStatus::Hit && SnappedHit.Index == GridHit.Index &&
				FVector::DistSquared(SnappedHit.Point, Snapped) <= FMath::Square(ProbeDistance * 0.01) &&
				FVector::DotProduct(SnappedHit.Normal, OutNormal) >= 0.999
				? SnappedHit.Point : GridHit.Point;
			if (!FromSurface(InLocalBounds, OutPoint, OutNormal, FMath::RoundToFloat(InYaw / 90.f) * 90.f, OutTransform)) return false;
			FVector AnchorPosition = OutTransform.GetLocation();
			if (bInFloorAnchor) AnchorPosition.Z += InLocalBounds.Min.Z + OutGridSize * 0.001;
			return VoxelCoord::FromWorld(AnchorPosition, OutGridSize, OutGridAnchor);
		}
	}
	if (bHitVoxelTerrain) return false;
	if (!bPhysicalHit) return false;
	const ASceneObjectActor* Support = Cast<ASceneObjectActor>(Hit.GetActor());
	if (!Support)
	{
		const UPrimitiveComponent* Component = Hit.GetComponent();
		if (!Component || Component->GetMobility() != EComponentMobility::Static) return false;
		FString ComponentPath = Component->GetPathName();
		for (FString Unprefixed = UWorld::RemovePIEPrefix(ComponentPath); Unprefixed != ComponentPath;
			Unprefixed = UWorld::RemovePIEPrefix(ComponentPath)) ComponentPath = MoveTemp(Unprefixed);
		const FSoftObjectPath WorldComponent(ComponentPath);
		if (!WorldComponent.IsValid()) return false;
		if (OutSource) OutSource->WorldComponent = WorldComponent;
	}
	if (Support && OutSupportObjectId) *OutSupportObjectId = ISceneActorInterface::Execute_GetActorID(Support);
	if (Support)
	{
		FGuid PartId;
		if (!Support->GetSceneObjectPartId(Hit.GetComponent(), PartId)) return false;
		if (OutSupportPartId) *OutSupportPartId = PartId;
	}
	if (Support && Support->IsVoxelGridAnchored())
	{
		if (!Voxels || !Voxels->IsReady()) return false;
		OutGridSize = Voxels->BlockSize();
		OutNormal = Hit.ImpactNormal;
		FIntVector SupportCell;
		if (!VoxelCoord::FromWorld(Hit.ImpactPoint - OutNormal * 0.01, OutGridSize, SupportCell)) return false;
		const FVector Center = (FVector(SupportCell) + FVector(0.5)) * OutGridSize;
		const FVector Snapped = Hit.ImpactPoint + FVector::VectorPlaneProject(Center - Hit.ImpactPoint, OutNormal);
		const double ProbeDistance = FMath::Max(OutGridSize * 0.001, 0.01);
		FHitResult SnappedHit;
		const bool bSnappedHit = World->LineTraceSingleByChannel(SnappedHit, Snapped + OutNormal * ProbeDistance,
			Snapped - OutNormal * ProbeDistance, ECC_Visibility, Query);
		OutPoint = bSnappedHit && SnappedHit.GetComponent() == Hit.GetComponent() &&
			FVector::DistSquared(SnappedHit.ImpactPoint, Snapped) <= FMath::Square(ProbeDistance * 0.01) &&
			FVector::DotProduct(SnappedHit.ImpactNormal, OutNormal) >= 0.999
			? SnappedHit.ImpactPoint : Hit.ImpactPoint;
		if (!FromSurface(InLocalBounds, OutPoint, OutNormal, FMath::RoundToFloat(InYaw / 90.f) * 90.f, OutTransform)) return false;
		FVector AnchorPosition = OutTransform.GetLocation();
		if (bInFloorAnchor) AnchorPosition.Z += InLocalBounds.Min.Z + OutGridSize * 0.001;
		return VoxelCoord::FromWorld(AnchorPosition, OutGridSize, OutGridAnchor);
	}
	OutGridSize = 0.0;
	OutGridAnchor = FIntVector::ZeroValue;
	OutPoint = Hit.ImpactPoint;
	OutNormal = Hit.ImpactNormal;
	return FromSurface(InLocalBounds, OutPoint, OutNormal, InYaw, OutTransform);
}

bool FSceneObjectPlacement::FromSurface(const FBox& InLocalBounds, const FVector& InPoint, const FVector& InNormal, float InYaw, FTransform& OutTransform)
{
	if (InPoint.ContainsNaN() || InNormal.ContainsNaN() || InNormal.IsNearlyZero() || !FMath::IsFinite(InYaw)) return false;
	const FQuat Rotation = FRotator(0.0, FMath::UnwindDegrees(InYaw), 0.0).Quaternion();
	const FTransform Orientation(Rotation);
	FPlacementBox Box;
	if (!MakePlacementBox(InLocalBounds, Orientation, 0.0, Box) || Box.Extent.GetMin() <= 0.0) return false;
	const FVector Normal = InNormal.GetSafeNormal();
	double Radius = 0.0;
	for (int32 Index = 0; Index < 3; ++Index) Radius += Box.Extent[Index] * FMath::Abs(FVector::DotProduct(Normal, Box.Axes[Index]));
	const double MinimumProjection = FVector::DotProduct(Normal, Box.Center) - Radius;
	const FVector Location = InPoint - Normal * MinimumProjection;
	if (Location.ContainsNaN()) return false;
	OutTransform = FTransform(Rotation, Location);
	return true;
}

ESceneObjectPlacementOverlap FSceneObjectPlacement::QueryTerrain(const UVoxelModule& InVoxels, const FBox& InLocalBounds, const FTransform& InTransform)
{
	const FVoxelWorldRuntime* Runtime = InVoxels.GetRuntime();
	if (!Runtime) return ESceneObjectPlacementOverlap::Invalid;
	return QueryTerrainWithBlockReader(InVoxels, InLocalBounds, InTransform,
		[Runtime](const FIntVector& Position, FVoxelBlockState& State) { return Runtime->TryGetBlock(Position, State); });
}

ESceneObjectPlacementOverlap FSceneObjectPlacement::QueryTerrainWithBlockReader(const UVoxelModule& InVoxels,
	const FBox& InLocalBounds, const FTransform& InTransform, TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InReadBlock,
	const FVoxelCustomSourceGather* InGatherCustom, FString* OutError)
{
	const double Size = InVoxels.BlockSize();
	const FBox Bounds = InLocalBounds.TransformBy(InTransform);
	FIntVector Min;
	FIntVector Max;
	if (!Bounds.IsValid || !VoxelCoord::FromWorld(Bounds.Min, Size, Min) || !VoxelCoord::FromWorld(Bounds.Max, Size, Max))
		return ESceneObjectPlacementOverlap::Invalid;
	const auto Blocks = InVoxels.GetRegistry();
	const auto Shapes = InVoxels.GetShapes();
	if (!Blocks || !Shapes) return ESceneObjectPlacementOverlap::Invalid;
	FVoxelCustomSourceResults CustomSources;
	if (Blocks->CustomModelBoundsCm.IsValid)
	{
		FString Error;
		const FVoxelWorldRuntime* Runtime = InVoxels.GetRuntime();
		const EVoxelCustomSourceQuery Status = InGatherCustom ? (*InGatherCustom)(Bounds, CustomSources, Error) :
			Runtime ? Runtime->GatherCustomSources(Bounds, Size, {}, nullptr, CustomSources, Error) : EVoxelCustomSourceQuery::Invalid;
		if (Status != EVoxelCustomSourceQuery::Ready)
		{
			if (OutError) *OutError = Error;
			return Status == EVoxelCustomSourceQuery::NeedsData ? ESceneObjectPlacementOverlap::NeedsData : ESceneObjectPlacementOverlap::Invalid;
		}
	}
	FPlacementBox PlacementBox;
	if (!MakePlacementBox(InLocalBounds, InTransform, 0.1, PlacementBox)) return ESceneObjectPlacementOverlap::Invalid;
	auto CheckCell = [&](const FIntVector& Cell)
	{
		FVoxelBlockState State;
		if (!InReadBlock(Cell, State)) return ESceneObjectPlacementOverlap::NeedsData;
		if (State.IsAir()) return ESceneObjectPlacementOverlap::Clear;
		const FVoxelRuntimeDefinition* Block = Blocks->Find(State.TypeId);
		if (!Block) return ESceneObjectPlacementOverlap::Invalid;
		if (!Block->bSolid) return ESceneObjectPlacementOverlap::Clear;
		if (Block->Shape == EVoxelShapeKind::Custom)
		{
			const FVector WorldOrigin = FVector(Cell) * Size + FVector(Size * 0.5, Size * 0.5, 0.0);
			if (Block->ModelBoundsCm.IsValid && !FBox(WorldOrigin + Block->ModelBoundsCm.Min,
				WorldOrigin + Block->ModelBoundsCm.Max).Intersect(Bounds)) return ESceneObjectPlacementOverlap::Clear;
			uint64 TriangleCount = 0;
			for (const FVoxelBakedModelSection& Section : Block->BakedModel) TriangleCount += uint64(Section.Indices.Num()) / 3;
			const FVoxelWorldRuntime* Runtime = InVoxels.GetRuntime();
			if (!Runtime || TriangleCount > MAX_int32 / 2) return ESceneObjectPlacementOverlap::Invalid;
			const uint64 ScratchBytes = VoxelBoundedAllocation::ArrayBytes<FVoxelShapeQuad>(int32(TriangleCount)) +
				VoxelBoundedAllocation::ArrayBytes<FVector>(int32(TriangleCount * 2));
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ScratchLease;
			const TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources = Runtime->GetTerrainResources();
			if (ScratchBytes && !Resources->Acquire(Resources->GetControlConsumer(), EVoxelTerrainResourcePool::Working, ScratchBytes, ScratchLease))
			{
				if (OutError) *OutError = TEXT("CapacityBlocked: SceneObject Custom collision workspace");
				return ESceneObjectPlacementOverlap::Invalid;
			}
			const FVector ModelOrigin = FVector(0.5, 0.5, 0.0) + Block->ModelOffsetCm / Size;
			FVoxelResolvedShape Surface;
			Surface.Quads.Reserve(int32(TriangleCount));
			for (const FVoxelBakedModelSection& Section : Block->BakedModel)
			{
				if (Section.Indices.Num() % 3 != 0) return ESceneObjectPlacementOverlap::Invalid;
				for (int32 Index = 0; Index + 2 < Section.Indices.Num(); Index += 3)
				{
					const int32 A = Section.Indices[Index];
					const int32 B = Section.Indices[Index + 1];
					const int32 C = Section.Indices[Index + 2];
					if (!Section.PositionsCm.IsValidIndex(A) || !Section.PositionsCm.IsValidIndex(B) || !Section.PositionsCm.IsValidIndex(C))
						return ESceneObjectPlacementOverlap::Invalid;
					FVoxelShapeQuad& Triangle = Surface.Quads.AddDefaulted_GetRef();
					Triangle.Vertices[0] = ModelOrigin + Section.PositionsCm[A] / Size;
					Triangle.Vertices[1] = ModelOrigin + Section.PositionsCm[B] / Size;
					Triangle.Vertices[2] = ModelOrigin + Section.PositionsCm[C] / Size;
					Triangle.Vertices[3] = Triangle.Vertices[2];
				}
			}
			if (IntersectsCollisionSurface(PlacementBox, Surface, Cell, Size)) return ESceneObjectPlacementOverlap::Overlap;
			return ESceneObjectPlacementOverlap::Clear;
		}
		const FVoxelResolvedShape* Shape = Block->FindShape(*Shapes, State.State);
		if (!Shape) return ESceneObjectPlacementOverlap::Invalid;
		const ESceneObjectPlacementOverlap Result = QueryVoxelShape(*Shape, Cell, Size, InLocalBounds, InTransform);
		return Result;
	};
	for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
		for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
			for (int32 X = Min.X; X <= Max.X; ++X)
			{
				const ESceneObjectPlacementOverlap Result = CheckCell(FIntVector(X, Y, Z));
				if (OutError && Result == ESceneObjectPlacementOverlap::Overlap)
				{
					*OutError = FString::Printf(TEXT("SceneObject.VoxelOverlap at (%d, %d, %d)"), X, Y, Z);
				}
				if (Result != ESceneObjectPlacementOverlap::Clear) return Result;
			}
	for (const FIntVector& Cell : CustomSources.Sources)
	{
		if (Cell.X >= Min.X && Cell.X <= Max.X && Cell.Y >= Min.Y && Cell.Y <= Max.Y && Cell.Z >= Min.Z && Cell.Z <= Max.Z) continue;
		const ESceneObjectPlacementOverlap Result = CheckCell(Cell);
		if (Result != ESceneObjectPlacementOverlap::Clear) return Result;
	}
	return ESceneObjectPlacementOverlap::Clear;
}

ESceneObjectPlacementOverlap FSceneObjectPlacement::QueryVoxelShape(const FVoxelResolvedShape& InShape, const FIntVector& InCell,
	double InBlockSize, const FBox& InLocalBounds, const FTransform& InTransform)
{
	if (!FMath::IsFinite(InBlockSize) || InBlockSize <= 0.0) return ESceneObjectPlacementOverlap::Invalid;
	if (InShape.CollisionBoxes.IsEmpty()) return ESceneObjectPlacementOverlap::Clear;
	// Terrain collision emits a full cube directly before considering authored quads.
	const bool bFullCube = InShape.CollisionBoxes.Num() == 1 && InShape.CollisionBoxes[0].Min == FVector::ZeroVector &&
		InShape.CollisionBoxes[0].Max == FVector::OneVector;
	const bool bHasSlopedSurface = InShape.Quads.ContainsByPredicate([](const FVoxelShapeQuad& Quad)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (FMath::IsNearlyEqual(Quad.Vertices[0][Axis], Quad.Vertices[1][Axis]) &&
				FMath::IsNearlyEqual(Quad.Vertices[0][Axis], Quad.Vertices[2][Axis]) &&
				FMath::IsNearlyEqual(Quad.Vertices[0][Axis], Quad.Vertices[3][Axis])) return false;
		}
		return true;
	});
	if (!bFullCube && bHasSlopedSurface && InShape.CollisionBoxes == InShape.SelectionBoxes)
	{
		FPlacementBox Box;
		if (!MakePlacementBox(InLocalBounds, InTransform, 0.1, Box)) return ESceneObjectPlacementOverlap::Invalid;
		return IntersectsCollisionSurface(Box, InShape, InCell, InBlockSize)
			? ESceneObjectPlacementOverlap::Overlap : ESceneObjectPlacementOverlap::Clear;
	}
	const FTransform CellTransform(FQuat::Identity, FVector(InCell) * InBlockSize, FVector(InBlockSize));
	for (const FBox& Box : InShape.CollisionBoxes)
	{
		const ESceneObjectPlacementOverlap Result = QueryBoxes(InLocalBounds, InTransform, Box, CellTransform);
		if (Result != ESceneObjectPlacementOverlap::Clear) return Result;
	}
	return ESceneObjectPlacementOverlap::Clear;
}

ESceneObjectPlacementOverlap FSceneObjectPlacement::QueryActors(const UWorld& InWorld, const FBox& InLocalBounds, const FTransform& InTransform,
	const FCollisionObjectQueryParams& InObjects, double InInset, const FCollisionQueryParams& InQuery, bool bInIgnoreVoxelTerrain)
{
	FPlacementBox Box;
	if (!MakePlacementBox(InLocalBounds, InTransform, InInset, Box))
	{
		return ESceneObjectPlacementOverlap::Invalid;
	}
	if (!bInIgnoreVoxelTerrain)
	{
		return InWorld.OverlapAnyTestByObjectType(Box.Center, InTransform.GetRotation(), InObjects, FCollisionShape::MakeBox(Box.Extent), InQuery)
			? ESceneObjectPlacementOverlap::Overlap : ESceneObjectPlacementOverlap::Clear;
	}
	TArray<FOverlapResult> Results;
	InWorld.OverlapMultiByObjectType(Results, Box.Center, InTransform.GetRotation(), InObjects, FCollisionShape::MakeBox(Box.Extent), InQuery);
	for (const FOverlapResult& Result : Results)
	{
		const UVoxelCollisionComponent* Collision = Cast<UVoxelCollisionComponent>(Result.GetComponent());
		if (!Collision || !Collision->IsTerrainCollision()) return ESceneObjectPlacementOverlap::Overlap;
	}
	return ESceneObjectPlacementOverlap::Clear;
}

ESceneObjectPlacementOverlap FSceneObjectPlacement::QueryBoxes(const FBox& InFirstBounds, const FTransform& InFirstTransform,
	const FBox& InSecondBounds, const FTransform& InSecondTransform, double InInset)
{
	FPlacementBox First;
	FPlacementBox Second;
	if (!MakePlacementBox(InFirstBounds, InFirstTransform, InInset, First) || !MakePlacementBox(InSecondBounds, InSecondTransform, InInset, Second))
	{
		return ESceneObjectPlacementOverlap::Invalid;
	}
	const FVector Delta = Second.Center - First.Center;
	auto Separates = [&](const FVector& Axis)
	{
		if (Axis.SizeSquared() <= UE_SMALL_NUMBER) return false;
		double FirstRadius = 0.0;
		double SecondRadius = 0.0;
		for (int32 Index = 0; Index < 3; ++Index)
		{
			FirstRadius += First.Extent[Index] * FMath::Abs(FVector::DotProduct(Axis, First.Axes[Index]));
			SecondRadius += Second.Extent[Index] * FMath::Abs(FVector::DotProduct(Axis, Second.Axes[Index]));
		}
		return FMath::Abs(FVector::DotProduct(Delta, Axis)) >= FirstRadius + SecondRadius;
	};
	for (int32 Index = 0; Index < 3; ++Index)
	{
		if (Separates(First.Axes[Index]) || Separates(Second.Axes[Index])) return ESceneObjectPlacementOverlap::Clear;
		for (int32 Other = 0; Other < 3; ++Other)
		{
			if (Separates(FVector::CrossProduct(First.Axes[Index], Second.Axes[Other]))) return ESceneObjectPlacementOverlap::Clear;
		}
	}
	return ESceneObjectPlacementOverlap::Overlap;
}

bool FSceneObjectPlacement::FindStandLocation(const UWorld& InWorld, const FVector& InDesired, float InRadius, float InHalfHeight,
	float InSearchDistance, float InStep, const FCollisionQueryParams& InQuery, FVector& OutLocation)
{
	if (InDesired.ContainsNaN() || !FMath::IsFinite(InRadius) || !FMath::IsFinite(InHalfHeight) ||
		!FMath::IsFinite(InSearchDistance) || !FMath::IsFinite(InStep) || InRadius <= 0.f ||
		InHalfHeight < InRadius || InSearchDistance < 0.f || InSearchDistance > 4096.f || InStep <= 0.f ||
		InSearchDistance / InStep > 4096.f)
	{
		return false;
	}
	const FVector End = InDesired - FVector::UpVector * InSearchDistance;
	const int32 Steps = FMath::CeilToInt(InSearchDistance / InStep);
	for (int32 Index = 0; Index <= Steps * 2; ++Index)
	{
		const float Offset = Index == 0 ? 0.f : FMath::Min(InSearchDistance, ((Index + 1) / 2) * InStep) * (Index % 2 ? 1.f : -1.f);
		const FVector Probe = InDesired + FVector::UpVector * Offset;
		if (InWorld.OverlapBlockingTestByChannel(Probe, FQuat::Identity, ECC_Pawn,
			FCollisionShape::MakeCapsule(InRadius, InHalfHeight), InQuery)) continue;
		FHitResult Hit;
		if (!InWorld.SweepSingleByObjectType(Hit, Probe, End, FQuat::Identity, FCollisionObjectQueryParams(ECC_WorldStatic),
			FCollisionShape::MakeCapsule(InRadius, InHalfHeight), InQuery) || Hit.bStartPenetrating || Hit.ImpactNormal.Z < 0.65f) continue;
		const FVector Candidate = Hit.Location + FVector::UpVector * 2.f;
		if (!InWorld.OverlapBlockingTestByChannel(Candidate, FQuat::Identity, ECC_Pawn,
			FCollisionShape::MakeCapsule(InRadius * 0.99f, InHalfHeight * 0.99f), InQuery))
		{
			OutLocation = Candidate;
			return true;
		}
	}
	return false;
}
