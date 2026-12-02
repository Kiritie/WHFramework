#pragma once

#include "Voxel/Generation/VoxelGenerationMath.h"

enum class EVoxelTerrainNoiseChannel : uint8
{
	Continentalness, Erosion, Ridge, WarpX, WarpY, Domain, LandformRelief, LandformPlateau,
	Hills, HillDetail, Valley, TerrainPlateau, Detail, Rain, Count
};

struct FVoxelScalarTerrainNoise
{
	static FORCEINLINE int32 Sample(EVoxelTerrainNoiseChannel, int32 Seed, int32 X, int32 Y, int32 Period, uint64 Salt)
	{
		return VoxelGeneration::Noise2D(Seed, X, Y, Period, Salt);
	}
};

// Owned by one row-range invocation. Each field has independent lattice and interpolation state.
struct FVoxelTerrainNoiseBatch
{
	int32 Sample(EVoxelTerrainNoiseChannel Channel, int32 Seed, int32 X, int32 Y, int32 Period, uint64 Salt);
	int32 GetLatticeLoads() const { return LatticeLoads; }

private:
	struct FAxis
	{
		int64 Start = 0;
		int32 Cell = 0;
		int32 Coordinate = 0;
		int32 Alpha = 0;
		bool Update(int32 Position, int32 Period, bool bReset);
	};
	struct FChannel
	{
		FAxis X, Y;
		uint64 Salt = 0;
		uint64 ColumnSeeds[2] = {};
		int32 Seed = 0;
		int32 Period = 0;
		int32 Values[4] = {};
		uint32 ValidCorners = 0;
	};
	FChannel Channels[static_cast<uint8>(EVoxelTerrainNoiseChannel::Count)];
	int32 LatticeLoads = 0;
};

class FVoxelTerrainGenerator;

// 同一工作批次内，坡度和海岸使用相邻列的自然高度。只保存命中过的绝对坐标。
struct FVoxelTerrainHeightBatch
{
	explicit FVoxelTerrainHeightBatch(const FVoxelTerrainGenerator& InTerrain) : Terrain(InTerrain) {}
	int32 Sample(int32 X, int32 Y);
	void Remember(int32 X, int32 Y, int32 Height);
	const FVoxelTerrainGenerator& Terrain;

private:
	static constexpr int32 ColumnCount = 64;
	static constexpr int32 RowCount = 8;
	struct FRow
	{
		int32 Y = MAX_int32;
		uint64 Valid = 0;
		int32 X[ColumnCount];
		int32 Heights[ColumnCount];
	};
	FRow Rows[RowCount];
	FVoxelTerrainNoiseBatch Noise;
};
