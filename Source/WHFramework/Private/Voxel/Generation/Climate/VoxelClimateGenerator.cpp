#include "Voxel/Generation/Climate/VoxelClimateGenerator.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/Terrain/VoxelTerrainNoiseBatch.h"

FVoxelClimateGenerator::FVoxelClimateGenerator(TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe)
    : Recipe(InRecipe)
{
}

FVoxelClimateSample FVoxelClimateGenerator::Sample(int32 InX, int32 InY) const
{
    const FVoxelGenerationSettings& Settings = Recipe->Settings;

    FVoxelClimateSample Result;

    Result.TemperatureQ15 = VoxelGeneration::Noise2D(
        Settings.Seed,
        InX,
        InY,
        Settings.ClimatePeriod,
        0x6D90B1191A5A1201ull);

    Result.MoistureQ15 = VoxelGeneration::Noise2D(
        Settings.Seed,
        InX,
        InY,
        Settings.ClimatePeriod,
        0x2169A938707B0147ull);

    const FVoxelTerrainClimateSample TerrainClimate = SampleTerrainClimate(InX, InY);
    Result.ContinentalnessQ15 = TerrainClimate.ContinentalnessQ15;
    Result.ErosionQ15 = TerrainClimate.ErosionQ15;
    Result.RidgeQ15 = TerrainClimate.RidgeQ15;
    return Result;
}

template<typename NoiseType>
static int32 SampleTerrainRidge(const FVoxelGenerationSettings& Settings, int32 InX, int32 InY, NoiseType& Noise)
{
    return Noise.Sample(EVoxelTerrainNoiseChannel::Ridge, Settings.Seed, InX, InY, Settings.MountainPeriod, 0x7A835FDE28C04E51ull);
}

template<typename NoiseType>
static FVoxelTerrainClimateSample SampleTerrainClimateFields(const FVoxelGenerationSettings& Settings,
    int32 InX, int32 InY, NoiseType& Noise)
{
    const int32 ContinentalnessQ15 = Noise.Sample(EVoxelTerrainNoiseChannel::Continentalness,
        Settings.Seed,
        InX,
        InY,
        Settings.ContinentalPeriod,
        0x9B8D72D6C5AE4C13ull);

    const int32 ErosionQ15 = Noise.Sample(EVoxelTerrainNoiseChannel::Erosion,
        Settings.Seed,
        InX,
        InY,
        Settings.ErosionPeriod,
        0x58C3EEB621C8109Dull);

    return FVoxelTerrainClimateSample(ContinentalnessQ15, ErosionQ15, SampleTerrainRidge(Settings, InX, InY, Noise));
}

FVoxelTerrainClimateSample FVoxelClimateGenerator::SampleTerrainClimate(int32 InX, int32 InY) const
{
    FVoxelScalarTerrainNoise Noise;
    return SampleTerrainClimateFields(Recipe->Settings, InX, InY, Noise);
}

FVoxelTerrainClimateSample FVoxelClimateGenerator::SampleTerrainClimate(int32 InX, int32 InY, FVoxelTerrainNoiseBatch& InNoise) const
{
    return SampleTerrainClimateFields(Recipe->Settings, InX, InY, InNoise);
}

int32 FVoxelClimateGenerator::SampleRidgeQ15(int32 InX, int32 InY) const
{
    FVoxelScalarTerrainNoise Noise;
    return SampleTerrainRidge(Recipe->Settings, InX, InY, Noise);
}
