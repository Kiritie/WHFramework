#include "Voxel/Generation/Hydrology/VoxelHydrologyMacroInput.h"

#include "Voxel/Generation/VoxelGenerationMath.h"

bool FVoxelHydrologyRegionSample::IsValid() const
{
    return GroundZ >= -32768 && GroundZ <= 32768 && RainWeight <= 10000 &&
        (!IsReceiver() || (WaterZ > GroundZ && WaterZ <= 32768 && (WaterId.High != 0 || WaterId.Low != 0)));
}

uint64 FVoxelHydrologyRegionSample::AppendFingerprint(uint64 InFingerprint) const
{
    InFingerprint = VoxelGeneration::Mix(InFingerprint ^ uint64(uint32(GroundZ)));
    InFingerprint = VoxelGeneration::Mix(InFingerprint ^ RainWeight ^ uint64(uint32(WaterZ)));
    return VoxelGeneration::Mix(InFingerprint ^ WaterId.High ^ WaterId.Low);
}

bool FVoxelHydrologyMacroInput::IsCell(const FIntPoint& InCell, const int32 InCellSize)
{
    const int64 Minimum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, InCellSize);
    const int64 Maximum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, InCellSize);
    return InCell.X >= Minimum && InCell.Y >= Minimum && InCell.X <= Maximum && InCell.Y <= Maximum;
}

bool FVoxelHydrologyMacroInput::IsRegion(const FVoxelHydrologyRegionKey& InKey,
    const FVoxelGenerationSettings& InSettings)
{
    if (InSettings.HydrologyCellSize <= 0 || InSettings.HydrologyRegionSide <= 0)
    {
        return false;
    }
    const int64 Minimum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, InSettings.HydrologyCellSize);
    const int64 Maximum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, InSettings.HydrologyCellSize) + 1;
    const int64 StartX = int64(InKey.Coordinate.X) * InSettings.HydrologyRegionSide;
    const int64 StartY = int64(InKey.Coordinate.Y) * InSettings.HydrologyRegionSide;
    return StartX < Maximum && StartY < Maximum &&
        StartX + InSettings.HydrologyRegionSide > Minimum &&
        StartY + InSettings.HydrologyRegionSide > Minimum;
}

bool FVoxelHydrologyMacroInput::GetRegionInputRange(const FVoxelHydrologyRegionKey& InKey, const FVoxelGenerationSettings& InSettings,
    FIntPoint& OutFirst, FIntPoint& OutLast)
{
    if (!IsRegion(InKey, InSettings) || InSettings.HydrologyHaloCells < 0 || InSettings.HydrologyHaloCells > InSettings.HydrologyRegionSide)
        return false;
    const int32 Side = InSettings.HydrologyRegionSide;
    const int32 Halo = InSettings.HydrologyHaloCells;
    const int64 Minimum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, InSettings.HydrologyCellSize);
    const int64 Maximum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, InSettings.HydrologyCellSize);
    const auto First = [&](int32 Region) { return int32(VoxelGeneration::FloorDivideWide(FMath::Max(Minimum, int64(Region) * Side - Halo), Side)); };
    const auto Last = [&](int32 Region) { return int32(VoxelGeneration::FloorDivideWide(FMath::Min(Maximum, (int64(Region) + 1) * Side - 1 + Halo), Side)); };
    OutFirst = FIntPoint(First(InKey.Coordinate.X), First(InKey.Coordinate.Y));
    OutLast = FIntPoint(Last(InKey.Coordinate.X), Last(InKey.Coordinate.Y));
    return true;
}

EVoxelHydrologyClosureRead FVoxelHydrologyMacroInput::Read(const FVoxelGenerationSettings& Settings,
    const FIntPoint& InCell, FTileLookup InLookup, FRequestTile InRequestTile,
    FVoxelHydrologyRegionSample& OutSample, FIntPoint& OutWorldPosition, FString& OutError)
{
    OutError.Reset();
    if (Settings.HydrologyCellSize <= 0 || Settings.HydrologyRegionSide <= 0 || Settings.HydrologyHaloCells < 0)
    {
        OutError = TEXT("Invalid hydrology macro input settings");
        return EVoxelHydrologyClosureRead::Failed;
    }
    const int64 MinimumCell = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, Settings.HydrologyCellSize);
    const int64 MaximumCell = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, Settings.HydrologyCellSize);
    if (InCell.X < MinimumCell || InCell.X > MaximumCell || InCell.Y < MinimumCell || InCell.Y > MaximumCell)
    {
        OutError = TEXT("Invalid hydrology component cell outside world domain");
        return EVoxelHydrologyClosureRead::Failed;
    }
    const FVoxelHydrologyRegionKey Owner{FIntPoint(
        VoxelGeneration::FloorDivide(InCell.X, Settings.HydrologyRegionSide),
        VoxelGeneration::FloorDivide(InCell.Y, Settings.HydrologyRegionSide))};
    const int64 Side = Settings.HydrologyRegionSide;
    const int64 Halo = Settings.HydrologyHaloCells;
    const int64 MinimumOwner = VoxelGeneration::FloorDivideWide(MinimumCell, Side);
    const int64 MaximumOwner = VoxelGeneration::FloorDivideWide(MaximumCell, Side);
    // 只有 halo 覆盖当前格的区域才可能提供湖泊。按原有 Y、X 顺序遍历精确范围。
    const int64 FirstX = FMath::Max(MinimumOwner, VoxelGeneration::FloorDivideWide(int64(InCell.X) - Halo, Side));
    const int64 LastX = FMath::Min(MaximumOwner, VoxelGeneration::FloorDivideWide(int64(InCell.X) + Halo, Side));
    const int64 FirstY = FMath::Max(MinimumOwner, VoxelGeneration::FloorDivideWide(int64(InCell.Y) - Halo, Side));
    const int64 LastY = FMath::Min(MaximumOwner, VoxelGeneration::FloorDivideWide(int64(InCell.Y) + Halo, Side));
    const FVoxelHydrologyPlan* Tile = InLookup(Owner);
    if (!Tile)
    {
        // 相邻湖泊覆盖范围只依赖格坐标，主块未就绪时也能登记本次读取需要的全部输入。
        for (int64 Y = FirstY; Y <= LastY; ++Y)
        {
            for (int64 X = FirstX; X <= LastX; ++X)
            {
                const FVoxelHydrologyRegionKey Key{FIntPoint(int32(X), int32(Y))};
                if ((Key == Owner || !InLookup(Key)) && !InRequestTile(Key, OutError))
                {
                    return EVoxelHydrologyClosureRead::Failed;
                }
            }
        }
        return EVoxelHydrologyClosureRead::Pending;
    }
    const int64 LocalX = int64(InCell.X) - Tile->Grid.WorldMinCell.X;
    const int64 LocalY = int64(InCell.Y) - Tile->Grid.WorldMinCell.Y;
    if (LocalX < 0 || LocalY < 0 || LocalX >= Tile->Grid.Width || LocalY >= Tile->Grid.Height)
    {
        OutError = TEXT("Canonical hydrology tile does not contain its owned cell");
        return EVoxelHydrologyClosureRead::Failed;
    }
    const uint32 Index = Tile->Grid.ToIndex(int32(LocalX), int32(LocalY));
    if (!Tile->Grid.GroundPlane.IsValidIndex(int32(Index)) ||
        !Tile->Grid.RainWeight.IsValidIndex(int32(Index)))
    {
        OutError = TEXT("Canonical hydrology tile has incomplete macro inputs");
        return EVoxelHydrologyClosureRead::Failed;
    }
    FVoxelHydrologyRegionSample Sample;
    FIntPoint WorldPosition;
    bool bReceiver = false;
    if (!Tile->Grid.TryToWorldVoxelXY(Index, WorldPosition))
    {
        OutError = TEXT("Canonical hydrology node has no world position");
        return EVoxelHydrologyClosureRead::Failed;
    }
    Sample.GroundZ = Tile->Grid.GroundPlane[Index];
    Sample.RainWeight = Tile->Grid.RainWeight[Index];
    if (const int32* Ocean = Tile->Grid.OceanOutlets.Find(Index))
    {
        bReceiver = true;
        Sample.WaterZ = *Ocean;
        Sample.WaterId = VoxelGeneration::MakeStableId(Settings.Seed,
            FIntVector(0, 0, Settings.SeaLevel), 0x4F4345414E524543ull, 0);
    }

    bool bMissing = false;
    bool bHasLakeReceiver = false;
    for (int64 LakeOwnerY = FirstY; LakeOwnerY <= LastY; ++LakeOwnerY)
    {
        for (int64 LakeOwnerX = FirstX; LakeOwnerX <= LastX; ++LakeOwnerX)
        {
            const FVoxelHydrologyRegionKey LakeOwner{FIntPoint(int32(LakeOwnerX), int32(LakeOwnerY))};
            const FVoxelHydrologyPlan* LakeTile = LakeOwner == Owner ? Tile : InLookup(LakeOwner);
            if (!LakeTile)
            {
                if (!InRequestTile(LakeOwner, OutError))
                {
                    return EVoxelHydrologyClosureRead::Failed;
                }
                bMissing = true;
                continue;
            }
            if (const FVoxelLakePlan* Lake = LakeTile->FindLakeAtOrigin(WorldPosition))
            {
                if (!bReceiver || Lake->WaterZ > Sample.WaterZ ||
                    (Lake->WaterZ == Sample.WaterZ && (!bHasLakeReceiver || Lake->Id < Sample.WaterId)))
                {
                    Sample.WaterZ = Lake->WaterZ;
                    Sample.WaterId = Lake->Id;
                    bHasLakeReceiver = true;
                }
                bReceiver = true;
            }
        }
    }
    if (bMissing)
    {
        return EVoxelHydrologyClosureRead::Pending;
    }
    OutSample = Sample;
    OutWorldPosition = WorldPosition;
    OutError.Reset();
    return EVoxelHydrologyClosureRead::Ready;
}
