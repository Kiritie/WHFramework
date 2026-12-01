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
	UPROPERTY(VisibleAnywhere) TArray<int32> Indices;
};
