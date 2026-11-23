#include "Scene/Object/ScenePlacementPreview.h"

#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
#include "Scene/Object/Voxel/VoxelSceneObjectData.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Interaction/VoxelEditTypes.h"
#include "Voxel/VoxelModule.h"

namespace
{
	UMaterialInterface* LoadPreviewMaterial()
	{
		return LoadObject<UMaterialInterface>(nullptr, TEXT("/WHFramework/Materials/Voxel/M_PlacementPreview.M_PlacementPreview"));
	}

	void AppendPreviewShape(const FVoxelResolvedShape& Geometry, const FVector& Offset, double BlockSize,
		TArray<FVector>& Vertices, TArray<int32>& Triangles, TArray<FVector>& Normals, TArray<FVector2D>& UVs)
	{
		for (const FVoxelShapeQuad& Quad : Geometry.Quads)
		{
			const int32 Base = Vertices.Num();
			const FVector Normal = FVector::CrossProduct(Quad.Vertices[1] - Quad.Vertices[0], Quad.Vertices[2] - Quad.Vertices[0]).GetSafeNormal();
			for (int32 Index = 0; Index < 4; ++Index)
			{
				Vertices.Add((Quad.Vertices[Index] + Offset) * BlockSize);
				Normals.Add(Normal);
				UVs.Add(Quad.UV[Index]);
			}
			Triangles.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
			if (Quad.bTwoSided)
			{
				const int32 BackBase = Vertices.Num();
				for (int32 Index = 0; Index < 4; ++Index)
				{
					Vertices.Add((Quad.Vertices[Index] + Offset) * BlockSize);
					Normals.Add(-Normal);
					UVs.Add(Quad.UV[Index]);
				}
				Triangles.Append({BackBase, BackBase + 2, BackBase + 1, BackBase, BackBase + 3, BackBase + 2});
			}
		}
	}
}

AScenePlacementPreview::AScenePlacementPreview()
{
	bReplicates = false;
	PrimaryActorTick.bCanEverTick = false;
	SetActorEnableCollision(false);
}

bool AScenePlacementPreview::PreviewVoxelPlacement(UVoxelModule& InModule, const FVoxelRuntimeDefinition& InBlock, AActor& InSource, const FVoxelEditIntent& InIntent, EVoxelEditCode& OutCode, FString& OutError)
{
	FVoxelInteractionPlan Plan;
	OutCode = InModule.PreviewPlacement(InIntent, &InSource, Plan, OutError);
	const EScenePlacementPreviewState PreviewState = OutCode == EVoxelEditCode::Accepted ? EScenePlacementPreviewState::Valid :
		OutCode == EVoxelEditCode::NeedsData ? EScenePlacementPreviewState::Waiting : EScenePlacementPreviewState::Invalid;
	return PresentVoxelPlacement(InModule, InBlock, InIntent, Plan, PreviewState) && OutCode == EVoxelEditCode::Accepted;
}

bool AScenePlacementPreview::PresentVoxelPlacement(const UVoxelModule& InModule, const FVoxelRuntimeDefinition& InBlock, const FVoxelEditIntent& InIntent, const FVoxelInteractionPlan& InPlan, EScenePlacementPreviewState InState)
{
	const auto Shapes = InModule.GetShapes();
	bool bPresented = false;
	const FVoxelCellEdit* Placed = InPlan.Cells.FindByPredicate([&InIntent](const FVoxelCellEdit& Cell) { return Cell.Position == InIntent.ExpectedPlacementAnchor; });
	const uint16 ShapeState = Placed ? Placed->Value.State :
		InBlock.Shape == EVoxelShapeKind::FullCube || InBlock.Shape == EVoxelShapeKind::Stair ? InIntent.PlacementYaw : 0;
	const FVoxelResolvedShape* Shape = InBlock.FindShape(*Shapes, ShapeState);
	if (Shape)
	{
		bPresented = PresentBlock(InBlock, ShapeState, *Shape, InIntent.ExpectedPlacementAnchor, InModule.BlockSize(), InState);
	}
	if (!bPresented)
	{
		SetActorHiddenInGame(true);
		return false;
	}
	const FVoxelTraceResult Hit = InModule.Trace(InIntent.Origin, InIntent.Direction);
	if (Hit.Status == EVoxelTraceStatus::Hit)
	{
		const FVector Center = (FVector(Hit.Index) + FVector(0.5)) * InModule.BlockSize();
		const FVector Normal = Hit.Normal.GetSafeNormal();
		const FMatrix GridFrame = FRotationMatrix::MakeFromZ(Normal);
		const FVector FaceCenter = Center + Normal * FVector::DotProduct(Hit.Point - Center, Normal);
		const FVector GridPoint = FaceCenter - (GridFrame.GetUnitAxis(EAxis::X) + GridFrame.GetUnitAxis(EAxis::Y)) * (InModule.BlockSize() * 0.5);
		ShowGrid(GridPoint, Normal, InModule.BlockSize());
	}
	else
	{
		HideGrid();
	}
	return true;
}

void AScenePlacementPreview::ShowGrid(const FVector& InPoint, const FVector& InNormal, double InSpacing)
{
	if (InPoint.ContainsNaN() || InNormal.ContainsNaN() || InNormal.IsNearlyZero() || !FMath::IsFinite(InSpacing) || InSpacing <= 0.0)
	{
		HideGrid();
		return;
	}
	if (!Grid)
	{
		Grid = NewObject<UProceduralMeshComponent>(this);
		Grid->SetupAttachment(RootComponent);
		Grid->SetAbsolute(true, true, true);
		Grid->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Grid->SetGenerateOverlapEvents(false);
		Grid->SetCanEverAffectNavigation(false);
		Grid->SetCastShadow(false);
		Grid->RegisterComponent();
	}
	if (GridSpacing != InSpacing)
	{
		UMaterialInterface* Material = LoadPreviewMaterial();
		if (!Material) { Grid->SetVisibility(false); return; }
		TArray<FVector> Vertices;
		TArray<int32> Triangles;
		TArray<FVector> Normals;
		TArray<FVector2D> UVs;
		const double Radius = InSpacing * 4.0;
		const double Width = FMath::Max(0.25, InSpacing * 0.015);
		auto AddLine = [&](const FVector& Start, const FVector& End, const FVector& Side)
		{
			const int32 Base = Vertices.Num();
			Vertices.Append({Start - Side, End - Side, End + Side, Start + Side});
			Triangles.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
			for (int32 Index = 0; Index < 4; ++Index) { Normals.Add(FVector::UpVector); UVs.Add(FVector2D::ZeroVector); }
		};
		for (int32 Index = -4; Index <= 4; ++Index)
		{
			const double Offset = Index * InSpacing;
			AddLine(FVector(-Radius, Offset, 0), FVector(Radius, Offset, 0), FVector(0, Width, 0));
			AddLine(FVector(Offset, -Radius, 0), FVector(Offset, Radius, 0), FVector(-Width, 0, 0));
		}
		Grid->CreateMeshSection(0, Vertices, Triangles, Normals, UVs, TArray<FColor>(), TArray<FProcMeshTangent>(), false);
		Grid->SetMaterial(0, Material);
		if (UMaterialInstanceDynamic* Tint = Grid->CreateDynamicMaterialInstance(0)) Tint->SetVectorParameterValue(TEXT("Tint"), FLinearColor(.35f, .65f, 1.f, .6f));
		GridSpacing = InSpacing;
	}
	const FVector Normal = InNormal.GetSafeNormal();
	Grid->SetWorldLocationAndRotation(InPoint + Normal * 0.3, FRotationMatrix::MakeFromZ(Normal).Rotator());
	Grid->SetVisibility(true);
}

void AScenePlacementPreview::HideGrid()
{
	if (Grid) Grid->SetVisibility(false);
}

bool AScenePlacementPreview::Present(UVoxelSceneObjectData* InDefinition, const FIntVector& InAnchor, uint8 InYaw, double InBlockSize, EScenePlacementPreviewState InState)
{
	FTransform PlacementTransform;
	if (!InDefinition || !InDefinition->TryGetPlacementTransform(InAnchor, InYaw, InBlockSize, InDefinition->UsesFloorAnchor(), PlacementTransform))
	{
		SetActorHiddenInGame(true);
		return false;
	}
	return PresentSceneObject(InDefinition, PlacementTransform, InState);
}

bool AScenePlacementPreview::PresentSceneObject(USceneObjectData* InDefinition, const FTransform& InTransform, EScenePlacementPreviewState InState)
{
	if (!IsValid(InDefinition) || !InTransform.IsValid() || GetNetMode() == NM_DedicatedServer)
	{
		SetActorHiddenInGame(true);
		return false;
	}
	if (Definition != InDefinition)
	{
		Definition = nullptr;
		if (!Rebuild(*InDefinition))
		{
			SetActorHiddenInGame(true);
			return false;
		}
		Definition = InDefinition;
		State = EScenePlacementPreviewState::None;
	}
	UpdatePresentation(InTransform, InState);
	return true;
}

bool AScenePlacementPreview::AddMesh(UStaticMesh* InMesh, const FTransform& InTransform, UMaterialInterface& InMaterial)
{
	if (!InMesh)
	{
		return false;
	}
	UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
	Component->SetupAttachment(RootComponent);
	Component->SetStaticMesh(InMesh);
	Component->SetRelativeTransform(InTransform);
	RegisterPreviewMesh(*Component, InMaterial);
	return true;
}

void AScenePlacementPreview::RegisterPreviewMesh(UMeshComponent& InComponent, UMaterialInterface& InMaterial)
{
	InComponent.SetCollisionEnabled(ECollisionEnabled::NoCollision);
	InComponent.SetGenerateOverlapEvents(false);
	InComponent.SetCanEverAffectNavigation(false);
	InComponent.SetCastShadow(false);
	InComponent.bReceivesDecals = false;
	for (int32 Index = 0; Index < InComponent.GetNumMaterials(); ++Index)
	{
		InComponent.SetMaterial(Index, &InMaterial);
		InComponent.CreateDynamicMaterialInstance(Index);
	}
	InComponent.RegisterComponent();
	Meshes.Add(&InComponent);
}

void AScenePlacementPreview::UpdatePresentation(const FTransform& InTransform, EScenePlacementPreviewState InState)
{
	SetActorTransform(InTransform);
	SetActorHiddenInGame(InState == EScenePlacementPreviewState::None);
	if (State != InState)
	{
		State = InState;
		RefreshTint(State);
	}
}

bool AScenePlacementPreview::Rebuild(USceneObjectData& InDefinition)
{
	ClearGeometry();
	UMaterialInterface* Material = LoadPreviewMaterial();
	if (!Material)
	{
		return false;
	}
	TArray<FSceneObjectVisualPart> PreviewParts;
	if (!InDefinition.GetPreviewVisualParts(PreviewParts)) return false;
	for (const FSceneObjectVisualPart& Part : PreviewParts)
	{
		if (!AddMesh(Part.Mesh.LoadSynchronous(), FTransform(Part.ClosedRotation, Part.ClosedOffset, Part.Scale), *Material))
		{
			return false;
		}
	}
	return !Meshes.IsEmpty();
}

void AScenePlacementPreview::ClearGeometry()
{
	for (UMeshComponent* Component : Meshes)
	{
		Component->DestroyComponent();
	}
	Meshes.Reset();
	Definition = nullptr;
	bBlockGeometry = false;
	State = EScenePlacementPreviewState::None;
}

bool AScenePlacementPreview::PresentBlock(const FVoxelRuntimeDefinition& InBlock, uint16 InShapeState, const FVoxelResolvedShape& InGeometry, const FIntVector& InAnchor, double InBlockSize, EScenePlacementPreviewState InState)
{
	if ((InGeometry.Quads.IsEmpty() && InBlock.BakedModel.IsEmpty()) ||
		InBlockSize <= 0. || !FMath::IsFinite(InBlockSize) || GetNetMode() == NM_DedicatedServer)
	{
		SetActorHiddenInGame(true);
		return false;
	}
	if (!bBlockGeometry || BlockTypeId != InBlock.TypeId || BlockShape != InBlock.Shape || BlockState != InShapeState || BlockSize != InBlockSize)
	{
		ClearGeometry();
		UMaterialInterface* Material = LoadPreviewMaterial();
		if (!Material)
		{
			SetActorHiddenInGame(true);
			return false;
		}
		TArray<FVector> Vertices;
		TArray<int32> Triangles;
		TArray<FVector> Normals;
		TArray<FVector2D> UVs;
		AppendPreviewShape(InGeometry, FVector::ZeroVector, InBlockSize, Vertices, Triangles, Normals, UVs);
		for (const FVoxelBakedModelSection& Section : InBlock.BakedModel)
		{
			const int32 Base = Vertices.Num();
			for (int32 Index = 0; Index < Section.PositionsCm.Num(); ++Index)
			{
				Vertices.Add(Section.PositionsCm[Index] + InBlock.ModelOffsetCm + FVector(InBlockSize * 0.5, InBlockSize * 0.5, 0.0));
				Normals.Add(Section.Normals[Index]);
				UVs.Add(Section.UVs[Index]);
			}
			for (const int32 Index : Section.Indices) Triangles.Add(Base + Index);
		}
		UProceduralMeshComponent* Component = NewObject<UProceduralMeshComponent>(this);
		Component->SetupAttachment(RootComponent);
		Component->CreateMeshSection(0, Vertices, Triangles, Normals, UVs, TArray<FColor>(), TArray<FProcMeshTangent>(), false);
		RegisterPreviewMesh(*Component, *Material);
		bBlockGeometry = true;
		BlockTypeId = InBlock.TypeId;
		BlockShape = InBlock.Shape;
		BlockState = InShapeState;
		BlockSize = InBlockSize;
	}
	UpdatePresentation(FTransform(FRotator::ZeroRotator, FVector(InAnchor) * InBlockSize), InState);
	return true;
}


void AScenePlacementPreview::RefreshTint(EScenePlacementPreviewState InState)
{
	const FLinearColor Color = InState == EScenePlacementPreviewState::Valid ? FLinearColor(.08f, .5f, 1.f)
		: InState == EScenePlacementPreviewState::Invalid ? FLinearColor(1.f, .15f, .08f) : FLinearColor(.65f, .65f, .65f);
	for (UMeshComponent* Component : Meshes)
	{
		for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
		{
			UMaterialInstanceDynamic* Material = CastChecked<UMaterialInstanceDynamic>(Component->GetMaterial(Index));
			Material->SetVectorParameterValue(TEXT("Tint"), Color);
		}
	}
}
