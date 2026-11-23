#pragma once

#include "CoreMinimal.h"
#include "Voxel/Rendering/VoxelRenderTypes.h"
#include "VoxelBakedModel.generated.h"

class UMaterialInterface;

/** A published part of an authored model. Positions are relative to the voxel origin in centimeters. */
USTRUCT()
struct WHFRAMEWORK_API FVoxelBakedModelSection
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere) TArray<FVector> PositionsCm;
	UPROPERTY(VisibleAnywhere) TArray<FVector> Normals;
	UPROPERTY(VisibleAnywhere) TArray<FVector2D> UVs;
	UPROPERTY(VisibleAnywhere) TArray<FLinearColor> VertexColors;
	UPROPERTY(VisibleAnywhere) TArray<int32> Indices;
	UPROPERTY(VisibleAnywhere) FLinearColor Color = FLinearColor::White;
	UPROPERTY(VisibleAnywhere) uint8 Surface = 0;
	UPROPERTY(VisibleAnywhere) float Roughness = 0.8f;
	UPROPERTY(VisibleAnywhere) float Metallic = 0.0f;
	UPROPERTY(VisibleAnywhere) float Emissive = 0.0f;
	UPROPERTY(VisibleAnywhere) TSoftObjectPtr<UMaterialInterface> Material;
	/** Assigned by the world material bake; equal appearances share a bank. */
	UPROPERTY(VisibleAnywhere) EVoxelRenderGroup BakedRenderGroup = EVoxelRenderGroup::Opaque;
	UPROPERTY(VisibleAnywhere) int32 BakedMaterialBank = -1;
};
