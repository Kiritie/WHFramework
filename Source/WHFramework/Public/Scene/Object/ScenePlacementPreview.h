#pragma once

#include "Common/Base/WHActor.h"
#include "Voxel/Geometry/VoxelShapeTypes.h"
#include "ScenePlacementPreview.generated.h"

class UStaticMeshComponent;
class UMeshComponent;
class UStaticMesh;
class UMaterialInterface;
class UVoxelSceneObjectData;
class USceneObjectData;
class UProceduralMeshComponent;
class UVoxelModule;
struct FVoxelEditIntent;
struct FVoxelInteractionPlan;
struct FVoxelRuntimeDefinition;
enum class EVoxelEditCode : uint8;

enum class EScenePlacementPreviewState : uint8
{
	None,
	Waiting,
	Valid,
	Invalid
};

UCLASS(Transient, NotPlaceable)
class WHFRAMEWORK_API AScenePlacementPreview : public AWHActor
{
	GENERATED_BODY()

public:
	AScenePlacementPreview();
	bool PreviewVoxelPlacement(UVoxelModule& InModule, const FVoxelRuntimeDefinition& InBlock, AActor& InSource, const FVoxelEditIntent& InIntent, EVoxelEditCode& OutCode, FString& OutError);
	bool PresentVoxelPlacement(const UVoxelModule& InModule, const FVoxelRuntimeDefinition& InBlock, const FVoxelEditIntent& InIntent, const FVoxelInteractionPlan& InPlan, EScenePlacementPreviewState InState);
	bool PresentSceneObject(USceneObjectData* InDefinition, const FTransform& InTransform, EScenePlacementPreviewState InState);
	bool Present(UVoxelSceneObjectData* InDefinition, const FIntVector& InAnchor, uint8 InYaw, double InBlockSize, EScenePlacementPreviewState InState);
	bool PresentBlock(const FVoxelRuntimeDefinition& InBlock, uint16 InShapeState, const FVoxelResolvedShape& InGeometry, const FIntVector& InAnchor, double InBlockSize, EScenePlacementPreviewState InState);
	void ShowGrid(const FVector& InPoint, const FVector& InNormal, double InSpacing);
	void HideGrid();

private:
	bool Rebuild(USceneObjectData& InDefinition);
	bool AddMesh(UStaticMesh* InMesh, const FTransform& InTransform, UMaterialInterface& InMaterial);
	void RegisterPreviewMesh(UMeshComponent& InComponent, UMaterialInterface& InMaterial);
	void UpdatePresentation(const FTransform& InTransform, EScenePlacementPreviewState InState);
	void RefreshTint(EScenePlacementPreviewState InState);
	void ClearGeometry();

	UPROPERTY(Transient)
	TObjectPtr<USceneObjectData> Definition;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMeshComponent>> Meshes;

	UPROPERTY(Transient)
	TObjectPtr<UProceduralMeshComponent> Grid;
	double GridSpacing = 0.0;
	bool bBlockGeometry = false;
	uint16 BlockTypeId = 0;
	EVoxelShapeKind BlockShape = EVoxelShapeKind::FullCube;
	uint16 BlockState = 0;
	double BlockSize = 0.;

	EScenePlacementPreviewState State = EScenePlacementPreviewState::None;
};
