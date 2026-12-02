#pragma once
#include "CoreMinimal.h"
#include "Voxel/Runtime/VoxelBlockState.h"
struct WHFRAMEWORK_API FVoxelSectionKey
{
    int32 X=0,Y=0,Z=0;
    bool operator==(const FVoxelSectionKey& B) const { return X==B.X&&Y==B.Y&&Z==B.Z; }
    bool operator!=(const FVoxelSectionKey& B) const { return !(*this==B); }
    bool operator<(const FVoxelSectionKey& B) const
    { return X!=B.X ? X<B.X : Y!=B.Y ? Y<B.Y : Z<B.Z; }
    friend uint32 GetTypeHash(const FVoxelSectionKey& K)
    { return HashCombineFast(HashCombineFast(::GetTypeHash(K.X),::GetTypeHash(K.Y)),::GetTypeHash(K.Z)); }
};
namespace VoxelCoord
{
    WHFRAMEWORK_API int32 FloorDiv(int32 V,int32 D);
    inline constexpr int32 RegionSectionsPerSide = 8;
    inline constexpr int32 RegionCellsPerSide = RegionSectionsPerSide * VoxelBlock::Size;
    inline constexpr int32 RegionSectionCount = RegionSectionsPerSide * RegionSectionsPerSide * RegionSectionsPerSide;
    inline constexpr int32 SceneColumnSectionsPerSide = RegionSectionsPerSide;
    inline constexpr int32 SceneColumnCellsPerSide = SceneColumnSectionsPerSide * VoxelBlock::Size;

    inline FIntVector RegionForSection(const FIntVector& SectionKey)
    {
        return FIntVector(FloorDiv(SectionKey.X, RegionSectionsPerSide), FloorDiv(SectionKey.Y, RegionSectionsPerSide),
            FloorDiv(SectionKey.Z, RegionSectionsPerSide));
    }

    inline FIntVector RegionForCell(const FIntVector& Cell)
    {
        return FIntVector(FloorDiv(Cell.X, RegionCellsPerSide), FloorDiv(Cell.Y, RegionCellsPerSide), FloorDiv(Cell.Z, RegionCellsPerSide));
    }

    inline bool TryRegionCellBounds(const FIntVector& Region, FIntVector& Min, FIntVector& Max)
    {
        constexpr int32 Limit = VoxelBlock::MaxAbsCoordinate / RegionCellsPerSide;
        if (Region.GetMin() < -Limit || Region.GetMax() >= Limit) return false;
        Min = Region * RegionCellsPerSide;
        Max = Min + FIntVector(RegionCellsPerSide);
        return true;
    }

    inline FIntVector SceneColumnForSection(const FIntVector& SectionKey)
    {
        return FIntVector(FloorDiv(SectionKey.X, SceneColumnSectionsPerSide), FloorDiv(SectionKey.Y, SceneColumnSectionsPerSide), 0);
    }

    inline FIntRect SceneColumnCellBounds(const FIntVector& ColumnKey)
    {
        const FIntPoint Min(ColumnKey.X * SceneColumnCellsPerSide, ColumnKey.Y * SceneColumnCellsPerSide);
        return FIntRect(Min, Min + FIntPoint(SceneColumnCellsPerSide));
    }
    WHFRAMEWORK_API bool IsValid(const FIntVector& P);
    WHFRAMEWORK_API FVoxelSectionKey Section(const FIntVector& P);
    WHFRAMEWORK_API FIntVector Origin(const FVoxelSectionKey& K);
    WHFRAMEWORK_API FIntVector Local(const FIntVector& P);
    WHFRAMEWORK_API uint16 Linear(const FIntVector& L);
    WHFRAMEWORK_API FIntVector Unlinear(uint16 I);
    WHFRAMEWORK_API FIntVector Direction(uint8 Face);
    WHFRAMEWORK_API FVoxelSectionKey Neighbor(const FVoxelSectionKey& K,uint8 Face);
    WHFRAMEWORK_API bool FromWorld(const FVector& P,double BlockSize,FIntVector& Out);
    WHFRAMEWORK_API FVector ToWorld(const FIntVector& P,double BlockSize);
    WHFRAMEWORK_API bool IsValidSection(const FVoxelSectionKey& K,int32 MinZ,int32 MaxZ);
}
