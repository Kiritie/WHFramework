#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/Climate/VoxelClimateGenerator.h"
#include "Voxel/Generation/Landform/VoxelLandform.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/Terrain/VoxelTerrainNoiseBatch.h"

FVoxelTerrainGenerator::FVoxelTerrainGenerator(
    TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe,
    TSharedRef<const FVoxelClimateGenerator, ESPMode::ThreadSafe> InClimate)
    : Recipe(InRecipe)
    , Climate(InClimate)
    , Landform(InRecipe)
{
}

FVoxelLandformSample FVoxelTerrainGenerator::SampleLandform(int32 InX, int32 InY) const
{
    return Landform.SampleWithRidge(InX, InY, Climate->SampleRidgeQ15(InX, InY));
}

int32 FVoxelTerrainGenerator::SampleSurfaceHeight(int32 InX, int32 InY) const
{
    const FVoxelTerrainClimateSample ClimateSample = Climate->SampleTerrainClimate(InX, InY);
    const FVoxelLandformSample LandformSample = Landform.SampleWithRidge(InX, InY, ClimateSample.RidgeQ15);
    return SampleRawHeight(InX, InY, ClimateSample, LandformSample);
}

FVoxelTerrainHeightLandformSample FVoxelTerrainGenerator::SampleHeightAndLandform(int32 InX, int32 InY) const
{
    FVoxelTerrainHeightLandformSample Result;
    Result.SurfaceZ = SampleHeightAndLandformFromTerrainClimate(
        InX, InY, Climate->SampleTerrainClimate(InX, InY), Result.Landform);
    return Result;
}

FVoxelMacroTerrainSample FVoxelTerrainGenerator::SampleMacro(int32 InX, int32 InY) const
{
    return SampleMacroFromTerrainClimate(InX, InY, Climate->SampleTerrainClimate(InX, InY));
}

FVoxelMacroTerrainSample FVoxelTerrainGenerator::SampleMacro(int32 InX, int32 InY, FVoxelTerrainHeightBatch& InHeights) const
{
    if (&InHeights.Terrain != this) return SampleMacro(InX, InY);
    const FVoxelMacroTerrainSample Result = SampleMacroFromTerrainClimate(
        InX, InY, Climate->SampleTerrainClimate(InX, InY), &InHeights);
    InHeights.Remember(InX, InY, Result.SurfaceZ);
    return Result;
}

FVoxelMacroTerrainSample FVoxelTerrainGenerator::SampleMacro(int32 InX, int32 InY, const FVoxelClimateSample& InClimate,
    FVoxelTerrainHeightBatch* InHeights) const
{
    if (InHeights && &InHeights->Terrain != this) InHeights = nullptr;
    return SampleMacroFromTerrainClimate(InX, InY, FVoxelTerrainClimateSample(InClimate), InHeights);
}

FVoxelMacroTerrainSample FVoxelTerrainGenerator::SampleMacroFromTerrainClimate(
    int32 InX, int32 InY, const FVoxelTerrainClimateSample& InClimate, FVoxelTerrainHeightBatch* InHeights) const
{
    FVoxelMacroTerrainSample Result;
    Result.SurfaceZ = SampleHeightAndLandformFromTerrainClimate(InX, InY, InClimate, Result.Landform);
    Result.DensityHeight = Result.SurfaceZ;
    Result.SlopePermille = SampleSlopePermille(InX, InY, Result.SurfaceZ, InHeights);
    return Result;
}

int32 FVoxelTerrainGenerator::SampleHeightAndLandformFromTerrainClimate(
    int32 InX, int32 InY, const FVoxelTerrainClimateSample& InClimate, FVoxelLandformSample& OutLandform) const
{
    OutLandform = Landform.SampleWithRidge(InX, InY, InClimate.RidgeQ15);
    return SampleRawHeight(InX, InY, InClimate, OutLandform);
}

int32 FVoxelTerrainGenerator::SampleDensityQ16(
    const FIntVector& InCell,
    const FVoxelMacroTerrainSample& InMacro) const
{
    const int64 Density = (int64(InMacro.DensityHeight) - InCell.Z + 1) * 65536;
    return int32(FMath::Clamp<int64>(Density, MIN_int32, MAX_int32));
}

template<typename NoiseType>
static int32 SampleTerrainRawHeight(
    const FVoxelGenerationSettings& Settings,
    int32 InX,
    int32 InY,
    const FVoxelTerrainClimateSample& InClimate,
    const FVoxelLandformSample& InLandform, NoiseType& Noise)
{
    const FVoxelLandformGenerationSettings& Shape = Settings.Landform;
    const int32 Relief = InLandform.ReliefQ15;
    const int32 Hills = Noise.Sample(EVoxelTerrainNoiseChannel::Hills,
        Settings.Seed, InX, InY, Shape.HillsPeriod, 0x41E3B521AC5D7039ull);
    const int32 HillDetail = Noise.Sample(EVoxelTerrainNoiseChannel::HillDetail,
        Settings.Seed, InX, InY, Shape.HillsDetailPeriod, 0xA6432C559FAC107Bull);
    const int32 ValleyNoise = Noise.Sample(EVoxelTerrainNoiseChannel::Valley,
        Settings.Seed, InX, InY, Shape.ValleyPeriod, 0x21DFAD741E6C03B5ull);
    const int32 Plateau = Noise.Sample(EVoxelTerrainNoiseChannel::TerrainPlateau,
        Settings.Seed, InX, InY, Shape.PlateauPeriod, 0xA92162DC8805EE4Bull);
    const int32 Ridge = FMath::Abs(InClimate.RidgeQ15);
    const int32 Erosion = FMath::Clamp(
        32767 - FMath::Abs(InClimate.ErosionQ15), 8192, 32767);

    const int64 PlainHeight = static_cast<int64>(Relief) * Shape.PlainRelief / 32767;
    const int64 HillHeight = static_cast<int64>(Hills) * Shape.HillRelief / 32768 +
        static_cast<int64>(HillDetail) * Shape.HillsDetailRelief / 32768;
    const int64 HighlandHeight = Shape.HighlandUplift +
        static_cast<int64>(Hills) * Shape.HillRelief / 32768 +
        static_cast<int64>(Relief) * Shape.PlainRelief / 32768;
    const int64 RidgeSharp = static_cast<int64>(Ridge) * Ridge / 32767;
    const int64 MountainHeight = Shape.MountainBaseUplift +
        static_cast<int64>(Settings.MountainAmplitude) * RidgeSharp * Erosion /
            (32767ll * 32767) +
        static_cast<int64>(Relief) * Shape.HillRelief / 32768;
    const int64 PlateauHeight = Shape.PlateauUplift +
        static_cast<int64>(Plateau) * Shape.PlainRelief / 32767;
    const int64 BasinHeight = -static_cast<int64>(Shape.BasinDepth) +
        static_cast<int64>(Relief) * Shape.PlainRelief / 32767;

    int64 Height = static_cast<int64>(Settings.BaseHeight) +
        static_cast<int64>(InClimate.ContinentalnessQ15) * Settings.ContinentalAmplitude / 32768;
    Height += PlainHeight * InLandform.PlainQ15 / 32767;
    Height += HillHeight * InLandform.HillsQ15 / 32767;
    Height += HighlandHeight * InLandform.HighlandQ15 / 32767;
    Height += MountainHeight * InLandform.MountainQ15 / 32767;
    Height += PlateauHeight * InLandform.PlateauQ15 / 32767;
    Height += BasinHeight * InLandform.BasinQ15 / 32767;
    const int32 ValleyMask = FMath::Clamp(-ValleyNoise, 0, 32767);
    const int64 ValleyWeight = static_cast<int64>(InLandform.HillsQ15) +
        InLandform.HighlandQ15 + InLandform.MountainQ15;
    Height -= static_cast<int64>(ValleyMask) * Shape.ValleyDepth *
        FMath::Min<int64>(ValleyWeight, 32767) / (32767ll * 32767);

    Height += static_cast<int64>(Noise.Sample(EVoxelTerrainNoiseChannel::Detail,
        Settings.Seed,
        InX,
        InY,
        Settings.DetailPeriod,
        0xC5D43E93B87F6291ull)) * Settings.DetailAmplitude / 32768;

    const int32 Continental = InClimate.ContinentalnessQ15;
    const int64 OceanBias = Continental < -12000
        ? static_cast<int64>(Continental + 12000) * Settings.ContinentalAmplitude / 32768
        : 0;
    return static_cast<int32>(FMath::Clamp<int64>(
        Height + OceanBias, Settings.MinZ, static_cast<int64>(Settings.MaxZ) - 1));
}

int32 FVoxelTerrainGenerator::SampleRawHeight(int32 InX, int32 InY, const FVoxelTerrainClimateSample& InClimate,
    const FVoxelLandformSample& InLandform) const
{
    FVoxelScalarTerrainNoise Noise;
    return SampleTerrainRawHeight(Recipe->Settings, InX, InY, InClimate, InLandform, Noise);
}

int32 FVoxelTerrainGenerator::SampleSurfaceHeight(int32 InX, int32 InY, FVoxelTerrainNoiseBatch& InNoise) const
{
    const auto ClimateSample = Climate->SampleTerrainClimate(InX, InY, InNoise);
    const auto LandformSample = Landform.SampleWithRidge(InX, InY, ClimateSample.RidgeQ15, InNoise);
    return SampleTerrainRawHeight(Recipe->Settings, InX, InY, ClimateSample, LandformSample, InNoise);
}

void FVoxelTerrainHeightBatch::Remember(int32 X, int32 Y, int32 Height)
{
    FRow& Row = Rows[uint32(Y) % RowCount];
    if (Row.Y != Y)
    {
        Row.Y = Y;
        Row.Valid = 0;
    }
    const uint32 Column = uint32(X) % ColumnCount;
    Row.X[Column] = X;
    Row.Heights[Column] = Height;
    Row.Valid |= uint64(1) << Column;
}

int32 FVoxelTerrainHeightBatch::Sample(int32 X, int32 Y)
{
    const FRow& Row = Rows[uint32(Y) % RowCount];
    const uint32 Column = uint32(X) % ColumnCount;
    if (Row.Y == Y && (Row.Valid & (uint64(1) << Column)) && Row.X[Column] == X) return Row.Heights[Column];
    const int32 Height = Terrain.SampleSurfaceHeight(X, Y, Noise);
    Remember(X, Y, Height);
    return Height;
}

int32 FVoxelTerrainGenerator::SampleSlopePermille(int32 InX, int32 InY, int32 InCenterHeight,
    FVoxelTerrainHeightBatch* InHeights) const
{
    // 边缘使用相同距离的单侧差分，不把域外样本 Clamp 成重复边缘 cell。
    const int32 SampleX = static_cast<int32>(VoxelGeneration::IsWorldCell(int64(InX) + 4) ? int64(InX) + 4 : int64(InX) - 4);
    const int32 SampleY = static_cast<int32>(VoxelGeneration::IsWorldCell(int64(InY) + 4) ? int64(InY) + 4 : int64(InY) - 4);
    // 外部传入的气候可以不同于配方采样。因此只缓存独立求出的邻点高度。
    const int32 XHeight = InHeights ? InHeights->Sample(SampleX, InY) : SampleSurfaceHeight(SampleX, InY);
    const int32 YHeight = InHeights ? InHeights->Sample(InX, SampleY) : SampleSurfaceHeight(InX, SampleY);

    const int64 Delta = FMath::Max(
        FMath::Abs(int64(XHeight) - InCenterHeight),
        FMath::Abs(int64(YHeight) - InCenterHeight));

    return int32(FMath::Clamp<int64>(Delta * 250, 0, 1000));
}
