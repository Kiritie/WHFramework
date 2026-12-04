#pragma once

#include "CoreMinimal.h"
#include "Voxel/Generation/VoxelGenerationRecipe.h"
#include "Voxel/Generation/Landform/VoxelLandform.h"

class FVoxelClimateGenerator;
struct FVoxelTerrainClimateSample;
struct FVoxelTerrainNoiseBatch;
struct FVoxelTerrainHeightBatch;

struct WHFRAMEWORK_API FVoxelTerrainHeightLandformSample
{
    int32 SurfaceZ = 0;
    FVoxelLandformSample Landform;
};

class WHFRAMEWORK_API FVoxelTerrainGenerator
{
public:
    FVoxelTerrainGenerator(
        TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe,
        TSharedRef<const FVoxelClimateGenerator, ESPMode::ThreadSafe> InClimate);

public:
    int32 SampleSurfaceHeight(int32 InX, int32 InY) const;
    int32 SampleSurfaceHeight(int32 InX, int32 InY, FVoxelTerrainNoiseBatch& InNoise) const;
    FVoxelTerrainHeightLandformSample SampleHeightAndLandform(int32 InX, int32 InY) const;
    FVoxelMacroTerrainSample SampleMacro(int32 InX, int32 InY) const;
    FVoxelMacroTerrainSample SampleMacro(int32 InX, int32 InY, FVoxelTerrainHeightBatch& InHeights) const;
    FVoxelMacroTerrainSample SampleMacro(int32 InX, int32 InY, const FVoxelClimateSample& InClimate,
        FVoxelTerrainHeightBatch* InHeights = nullptr) const;
    FVoxelLandformSample SampleLandform(int32 InX, int32 InY) const;
    int32 SampleDensityQ16(const FIntVector& InCell, const FVoxelMacroTerrainSample& InMacro) const;

private:
    int32 SampleHeightAndLandformFromTerrainClimate(int32 InX, int32 InY,
        const FVoxelTerrainClimateSample& InClimate, FVoxelLandformSample& OutLandform) const;
    FVoxelMacroTerrainSample SampleMacroFromTerrainClimate(int32 InX, int32 InY, const FVoxelTerrainClimateSample& InClimate,
        FVoxelTerrainHeightBatch* InHeights = nullptr) const;
    int32 SampleRawHeight(int32 InX, int32 InY, const FVoxelTerrainClimateSample& InClimate,
        const FVoxelLandformSample& InLandform) const;
    int32 SampleSlopePermille(int32 InX, int32 InY, int32 InCenterHeight, FVoxelTerrainHeightBatch* InHeights) const;

private:
    TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> Recipe;
    TSharedRef<const FVoxelClimateGenerator, ESPMode::ThreadSafe> Climate;
    FVoxelLandformGenerator Landform;
};
