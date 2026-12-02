#pragma once

#include "Voxel/Generation/Hydrology/VoxelHydrology.h"

struct WHFRAMEWORK_API FVoxelRiverProjection
{
    int32 WaterPlane = 0;
    int32 DistanceCells = 0;
    double DistanceSquared = 0.0;
    FVoxelRiverShape Shape;
};

namespace VoxelHydrology
{
    inline int32 GetRiverSideWaterWidth(const int32 WetWidth, const int32 BankWidth, const int32 Depth, const int32 Bias)
    {
        const int32 Amplitude = FMath::Min(8, (WetWidth + 1) / 2);
        const int32 Shift = FMath::Clamp(FMath::DivideAndRoundNearest(Bias * Amplitude, 128),
            FMath::Max(FMath::Min(Depth, WetWidth) - WetWidth, BankWidth - 512),
            FMath::Min(256 - WetWidth, BankWidth - 1));
        return WetWidth + Shift;
    }

    inline int32 InterpolateRiverWaterLevel(const int32 First, const int32 Second, const int32 Along, const int32 Length)
    {
        const int64 Drop = int64(First) - Second;
        const int64 Magnitude = FMath::DivideAndRoundNearest(FMath::Abs(Drop) * Along, int64(Length));
        return int32(Drop >= 0 ? int64(First) - Magnitude : int64(First) + Magnitude);
    }

    WHFRAMEWORK_API bool ProjectRiverSegment(const FVoxelRiverMeanderPoint& InA,
        const FVoxelRiverMeanderPoint& InB, const FIntPoint& InSample,
        FVoxelRiverProjection& OutProjection);

    WHFRAMEWORK_API bool SampleRiverCorridorCap(const FVoxelRiverMeanderPoint& InA,
        const FVoxelRiverMeanderPoint& InB, const FVoxelTerrainGenerator& InTerrain,
        TFunctionRef<bool(const FIntPoint&)> InIsReceivingWater,
        int32& OutUpperWaterPlane, FIntPoint& OutLowestCell,
        FString& OutError, const TAtomic<bool>* InCancel = nullptr);

    WHFRAMEWORK_API bool SampleRiverCorridorCap(const FVoxelRiverMeanderPoint& InA,
        const FVoxelRiverMeanderPoint& InB, const FVoxelTerrainGenerator& InTerrain,
        int32& OutUpperWaterPlane, FString& OutError, const TAtomic<bool>* InCancel = nullptr);
}
