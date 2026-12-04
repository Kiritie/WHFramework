#pragma once

#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Streaming/VoxelInterest.h"

namespace VoxelCoarseFootprint
{
	struct FDisk
	{
		FIntPoint Center;
		int32 Radius;
		bool operator==(const FDisk&) const = default;
	};
	using FDisks = TArray<FDisk, TInlineAllocator<2>>;
	enum class EOwnership : uint8 { Outside, Partial, Full };

	inline int32 GetRadius(const FVoxelStreamingSource& Source, const int32 Stage)
	{
		if (!Source.Has(EVoxelStreamingCapability::WorldVisual)) return 0;
		const auto Ranges = VoxelViewLod::ResolveViewRanges(Source);
		const int32 Previous = Source.View.SurfaceRadiusCells > 0 ? Ranges.Surface : Ranges.Fine;
		return Stage == 0 ? (Source.View.SurfaceRadiusCells > 0 ? Ranges.Surface : 0) :
			(Source.View.MacroRadiusCells > 0 && Ranges.Macro > Previous ? Ranges.Macro : 0);
	}

	inline FDisk GetDisk(const FVoxelSourceInterest& View, const int32 Stage)
	{
		const auto Center = View.bHasStageCenters ? View.StageCenters[Stage] : View.Source.GetLayoutCenter();
		return {{Center.X, Center.Y}, GetRadius(View.Source, Stage)};
	}

	inline void Gather(const FVoxelInterestSet& Interest, FDisks (&Out)[2])
	{
		for (auto& Stage : Out) Stage.Reserve(Interest.Sources.Num());
		for (const auto& Pair : Interest.Sources)
		{
			for (int32 Stage = 0; Stage < 2; ++Stage)
			{
				const FDisk Disk = GetDisk(Pair.Value, Stage);
				if (Disk.Radius > 0) Out[Stage].Add(Disk);
			}
		}
	}

	template <class Range, class ToDisk>
	EOwnership Classify(const FVoxelTerrainSpatialKey& Key, const Range& Sources, ToDisk GetDisk)
	{
		constexpr int64 Unit = VoxelStreamingGeometry::SpatialBaseSideCells;
		const int64 Side = Key.SideCells();
		const int64 Left = int64(Key.Coordinate.X) * Side, Right = Left + Side;
		const int64 FirstRow = int64(Key.Coordinate.Y) * Side, LastRow = FirstRow + Side - Unit;
		bool bIntersects = false;
		for (const auto& Source : Sources)
		{
			const FDisk Disk = GetDisk(Source);
			const int64 NearRow = FMath::Clamp(VoxelStreamingGeometry::FloorDivide(Disk.Center.Y, Unit) * Unit, FirstRow, LastRow);
			int64 FirstX, PastX;
			if (!VoxelStreamingGeometry::TryGetCoarseDiskRow(Disk.Center, Disk.Radius, NearRow, FirstX, PastX) ||
				FirstX >= Right || PastX <= Left) continue;
			bIntersects = true;
			const int64 FarRow = FMath::Abs(FirstRow + Unit / 2 - Disk.Center.Y) >= FMath::Abs(LastRow + Unit / 2 - Disk.Center.Y) ? FirstRow : LastRow;
			if (VoxelStreamingGeometry::TryGetCoarseDiskRow(Disk.Center, Disk.Radius, FarRow, FirstX, PastX) &&
				FirstX <= Left && PastX >= Right) return EOwnership::Full;
		}
		return bIntersects ? EOwnership::Partial : EOwnership::Outside;
	}

	inline EOwnership Classify(const FVoxelTerrainSpatialKey& Key, const FDisks& Disks)
	{
		return Classify(Key, Disks, [](const FDisk& Disk) { return Disk; });
	}

	inline FVoxelTerrainSpatialKey Child(const FVoxelTerrainSpatialKey& Parent, const int32 Index)
	{
		check(Parent.Level > 0);
		return {Parent.Representation, Parent.Coordinate * 2 + FIntVector(Index & 1, Index >> 1, 0), uint8(Parent.Level - 1)};
	}

	inline bool SameMask(const FVoxelTerrainSpatialKey& Key, const FDisks& Old, const FDisks& Now)
	{
		const auto A = Classify(Key, Old), B = Classify(Key, Now);
		if (A != EOwnership::Partial && B != EOwnership::Partial) return A == B;
		for (int32 Index = 0; Index < 4; ++Index)
			if (!SameMask(Child(Key, Index), Old, Now)) return false;
		return true;
	}

	template<typename TileKeyType>
	bool IsRequested(const FVoxelTerrainSpatialKey& InColumn, const FDisks& InDisks, const TSet<TileKeyType>& InKeys)
	{
		if (InKeys.IsEmpty() || Classify(InColumn, InDisks) == EOwnership::Outside) return false;
		const FIntPoint Coordinate(InColumn.Coordinate.X, InColumn.Coordinate.Y);
		for (uint8 Level = InColumn.Level; Level <= VoxelStreamingGeometry::MaximumSpatialLevel; ++Level)
		{
			const int64 Scale = int64(1) << (Level - InColumn.Level);
			const FIntPoint Parent(int32(VoxelStreamingGeometry::FloorDivide(Coordinate.X, Scale)),
				int32(VoxelStreamingGeometry::FloorDivide(Coordinate.Y, Scale)));
			if (InKeys.Contains(TileKeyType{Parent, Level})) return true;
		}
		if (InColumn.Level == 0) return false;

		// 无祖先时只检查范围内的后代页。负坐标沿与规划器相同的向下取整规则比较。
		for (const TileKeyType& Tile : InKeys)
		{
			if (Tile.Level >= InColumn.Level) continue;
			const int64 Scale = int64(1) << (InColumn.Level - Tile.Level);
			if (VoxelStreamingGeometry::FloorDivide(Tile.Coordinate.X, Scale) != Coordinate.X ||
				VoxelStreamingGeometry::FloorDivide(Tile.Coordinate.Y, Scale) != Coordinate.Y) continue;
			const FVoxelTerrainSpatialKey Child{InColumn.Representation, {Tile.Coordinate.X, Tile.Coordinate.Y, 0}, Tile.Level};
			if (Classify(Child, InDisks) != EOwnership::Outside) return true;
		}
		return false;
	}

	inline void Append(const FVoxelTerrainSpatialKey& Key, const FDisks& Disks, const bool bWantOwned, TArray<FBox>& Out)
	{
		const auto Ownership = Classify(Key, Disks);
		if (Ownership == EOwnership::Partial)
		{
			for (int32 Index = 0; Index < 4; ++Index) Append(Child(Key, Index), Disks, bWantOwned, Out);
			return;
		}
		if ((Ownership == EOwnership::Full) != bWantOwned) return;
		const double Side = double(Key.SideCells());
		const double X = Key.Coordinate.X * Side, Y = Key.Coordinate.Y * Side;
		Out.Emplace(FVector(X, Y, -1.e12), FVector(X + Side, Y + Side, 1.e12));
	}
}
