#include "Voxel/Rendering/VoxelHeightfieldPageBuild.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"

namespace
{
	constexpr int32 GenerationSamples = 32;
	constexpr int32 MaximumBuildShards = 4096;
	constexpr int32 MaximumWindowDistantCells = 16384;

	bool AppendRequestedShards(const FVoxelTerrainBuildShard& InShard, int32 InStep, const FIntPoint& InOrigin,
		TConstArrayView<FIntRect> InRequestedColumns, TArray<FVoxelTerrainBuildShard>& OutShards, TArray<FIntRect>& OutUnsampled)
	{
		const FIntPoint Min = InOrigin + FIntPoint(InShard.LocalMinCells.X, InShard.LocalMinCells.Y);
		const FIntRect Bounds(Min, Min + FIntPoint(InShard.CellCounts.X, InShard.CellCounts.Y) * InStep);
		bool bIntersects = false;
		bool bCovered = false;
		for (const FIntRect& Requested : InRequestedColumns)
		{
			if (Requested.Contains(Bounds))
			{
				bCovered = true;
				break;
			}
			bIntersects |= Requested.Intersect(Bounds);
		}
		if (!bCovered && !bIntersects)
		{
			if (OutUnsampled.Num() == MaximumBuildShards) return false;
			OutUnsampled.Add(Bounds);
			return true;
		}
		// 触及圆边的最后一个采样四边形保留四角，圆外余量由原呈现裁切去掉。
		if (bCovered || InShard.CellCounts.X == 1)
		{
			if (OutShards.Num() == MaximumBuildShards) return false;
			OutShards.Add(InShard);
			return true;
		}
		const int32 Half = InShard.CellCounts.X / 2;
		for (int32 Y = 0; Y < 2; ++Y)
		{
			for (int32 X = 0; X < 2; ++X)
			{
				const FVoxelTerrainBuildShard Child{InShard.LocalMinCells + FIntVector(X, Y, 0) * Half * InStep,
					FIntVector(Half, Half, 0)};
				if (!AppendRequestedShards(Child, InStep, InOrigin, InRequestedColumns, OutShards, OutUnsampled)) return false;
			}
		}
		return true;
	}

	template<typename T>
	void InitializeGrid(TArray<T>& OutGrid, const int32 Count, const bool bClipped, const T& UncoveredValue = T{})
	{
		OutGrid.Reserve(Count);
		if (bClipped) OutGrid.Init(UncoveredValue, Count);
		else OutGrid.SetNumUninitialized(Count);
	}

	template<typename T>
	void CopyGrid(const TArray<T>& InSource, int32 InSide, TArray<T>& OutTarget, int32 OutSide, FIntPoint Offset)
	{
		for (int32 Y = 0; Y < InSide; ++Y)
			for (int32 X = 0; X < InSide; ++X)
				OutTarget[Offset.X + X + OutSide * (Offset.Y + Y)] = InSource[X + InSide * Y];
	}
}

bool FVoxelHeightfieldPageBuild::Initialize(const FVoxelTerrainGeometry& InGeometry, FString& OutError,
	TConstArrayView<FIntRect> InRequestedColumns)
{
	if (!InGeometry.Validate(OutError))
	{
		return false;
	}
	if (!InGeometry.Key.IsColumn())
	{
		OutError = TEXT("Heightfield page requires an explicit Surface or Macro geometry");
		return false;
	}
	FVoxelHeightfieldPageBuild Candidate;
	Candidate.Geometry = InGeometry;
	TArray<FVoxelTerrainBuildShard> FullShards;
	if (!VoxelStreamingGeometry::BuildShards(InGeometry, GenerationSamples, MaximumBuildShards, FullShards, OutError))
	{
		return false;
	}
	Candidate.bClipped = !InRequestedColumns.IsEmpty();
	if (Candidate.bClipped)
	{
		const int32 Side = int32(InGeometry.Key.SideCells());
		const FIntPoint Origin(InGeometry.Key.Coordinate.X * Side, InGeometry.Key.Coordinate.Y * Side);
		for (const FVoxelTerrainBuildShard& Shard : FullShards)
		{
			if (!AppendRequestedShards(Shard, InGeometry.SampleStepCells, Origin, InRequestedColumns,
				Candidate.Shards, Candidate.UnsampledColumns))
			{
				OutError = TEXT("Oversized: clipped heightfield page exceeds admitted window capacity");
				return false;
			}
		}
		if (Candidate.Shards.IsEmpty())
		{
			OutError = TEXT("Heightfield page has no requested sampling windows");
			return false;
		}
	}
	else
	{
		Candidate.Shards = MoveTemp(FullShards);
	}
	Candidate.Shards.Shrink();
	Candidate.UnsampledColumns.Shrink();
	Candidate.ShardBytes = VoxelBoundedAllocation::QuantizeBytes(Candidate.Shards.GetAllocatedSize()) +
		VoxelBoundedAllocation::QuantizeBytes(Candidate.UnsampledColumns.GetAllocatedSize());
	if (Candidate.MaximumRetainedBytes() > 24ull * 1024ull * 1024ull)
	{
		OutError = TEXT("Oversized: heightfield page completion exceeds retained-input capacity");
		return false;
	}
	*this = MoveTemp(Candidate);
	return true;
}

uint64 FVoxelHeightfieldPageBuild::MaximumRetainedBytes() const
{
	using namespace VoxelBoundedAllocation;
	const int64 Cells = Geometry.Key.SideCells() / FMath::Max(1, Geometry.SampleStepCells);
	if (Cells <= 0 || Cells > 256) return MAX_uint64;
	const int32 Side = int32(Cells + 1);
	const int32 Count = Side * Side;
	// Surface + Water 和 Macro 共用较大的 Surface 输出容量模型。
	return WorkerSharedBytes<FVoxelHeightfieldPageBuild>() + ShardBytes +
		4 * ArrayBytes<int32>(Count) + 2 * ArrayBytes<uint64>(Count) + ArrayBytes<FVoxelBlockState>(Count) + ArrayBytes<uint16>(Count) + 2 * ArrayBytes<uint8>(Count) +
		MaximumDistantBytes();
}

int32 FVoxelHeightfieldPageBuild::MaximumDistantCellCount() const
{
	const int64 Cells = Geometry.Key.SideCells() / FMath::Max(1, Geometry.SampleStepCells);
	if (Cells <= 0 || Cells > 256)
	{
		return 0;
	}
	const int32 Parts = int32((Cells + GenerationSamples - 1) / GenerationSamples);
	return MaximumWindowDistantCells * Parts * Parts;
}

uint64 FVoxelHeightfieldPageBuild::MaximumDistantBytes() const
{
	return VoxelBoundedAllocation::ArrayBytes<FVoxelDistantCell>(MaximumDistantCellCount());
}

bool FVoxelHeightfieldPageBuild::Advance(const FVoxelSurfaceProxyBuilder& InBuilder,
	FVoxelSurfaceTileData& OutData, bool& bOutComplete, FString& OutError, const TAtomic<bool>* InCancel)
{
	bOutComplete = false;
	if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
	if (!Shards.IsValidIndex(NextShard)) { OutError = TEXT("Heightfield page result was already taken"); return false; }
	if (!bAllocated)
	{
		SurfacePage.Key = {FIntPoint(Geometry.Key.Coordinate.X, Geometry.Key.Coordinate.Y), Geometry.Key.Level};
		SurfacePage.Geometry = Geometry;
		SurfacePage.Step = Geometry.SampleStepCells;
		SurfacePage.Side = int32(Geometry.Key.SideCells() / SurfacePage.Step) + 1;
		const int32 Count = SurfacePage.Side * SurfacePage.Side;
		InitializeGrid(SurfacePage.GroundZ, Count, bClipped, MIN_int32);
		InitializeGrid(SurfacePage.WaterZ, Count, bClipped, MIN_int32);
		InitializeGrid(SurfacePage.SurfaceStates, Count, bClipped);
		InitializeGrid(SurfacePage.Biome, Count, bClipped);
		InitializeGrid(SurfacePage.Flags, Count, bClipped);
		SurfacePage.RiverWetMask.SetNumZeroed(Count);
		SurfacePage.DistantCells.Reserve(MaximumDistantCellCount());
		bAllocated = true;
	}
	FVoxelSurfaceTileData Part;
	if (!InBuilder.Build(SurfacePage.Key, Part, OutError, InCancel, nullptr, nullptr, Geometry, &Shards[NextShard])) return false;
	if (Part.DistantCells.Num() > MaximumWindowDistantCells ||
		Part.DistantCells.Num() > MaximumDistantCellCount() - SurfacePage.DistantCells.Num())
	{ OutError = TEXT("Oversized: distant cells exceed admitted window capacity"); return false; }
	const FIntPoint Offset = Part.LocalMinCells / SurfacePage.Step;
	CopyGrid(Part.GroundZ, Part.Side, SurfacePage.GroundZ, SurfacePage.Side, Offset);
	CopyGrid(Part.WaterZ, Part.Side, SurfacePage.WaterZ, SurfacePage.Side, Offset);
	CopyGrid(Part.RiverWetMask, Part.Side, SurfacePage.RiverWetMask, SurfacePage.Side, Offset);
	CopyGrid(Part.SurfaceStates, Part.Side, SurfacePage.SurfaceStates, SurfacePage.Side, Offset);
	CopyGrid(Part.Biome, Part.Side, SurfacePage.Biome, SurfacePage.Side, Offset);
	CopyGrid(Part.Flags, Part.Side, SurfacePage.Flags, SurfacePage.Side, Offset);
	SurfacePage.Revision = FMath::Max(SurfacePage.Revision, Part.Revision);
	SurfacePage.DistantCells.Append(Part.DistantCells);
	if (++NextShard == Shards.Num())
	{
		if (bClipped)
		{
			SurfacePage.SampledShards = MoveTemp(Shards);
			SurfacePage.UnsampledColumns = MoveTemp(UnsampledColumns);
		}
		OutData = MoveTemp(SurfacePage);
		bOutComplete = true;
	}
	return true;
}

bool FVoxelHeightfieldPageBuild::Advance(const FVoxelMacroTerrainBuilder& InBuilder,
	FVoxelMacroTileData& OutData, bool& bOutComplete, FString& OutError, const TAtomic<bool>* InCancel)
{
	bOutComplete = false;
	if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
	if (!Shards.IsValidIndex(NextShard)) { OutError = TEXT("Heightfield page result was already taken"); return false; }
	if (!bAllocated)
	{
		MacroPage.Key = {FIntPoint(Geometry.Key.Coordinate.X, Geometry.Key.Coordinate.Y), Geometry.Key.Level};
		MacroPage.Geometry = Geometry;
		MacroPage.Step = Geometry.SampleStepCells;
		MacroPage.Side = int32(Geometry.Key.SideCells() / MacroPage.Step) + 1;
		const int32 Count = MacroPage.Side * MacroPage.Side;
		InitializeGrid(MacroPage.Height, Count, bClipped, MIN_int32);
		InitializeGrid(MacroPage.WaterHeight, Count, bClipped, MIN_int32);
		InitializeGrid(MacroPage.WaterKind, Count, bClipped);
		InitializeGrid(MacroPage.SurfaceStates, Count, bClipped);
		InitializeGrid(MacroPage.ForestCoverage, Count, bClipped);
		MacroPage.RiverWetMask.SetNumZeroed(Count);
		MacroPage.DistantCells.Reserve(MaximumDistantCellCount());
		bAllocated = true;
	}
	FVoxelMacroTileData Part;
	if (!InBuilder.Build(MacroPage.Key, Part, OutError, InCancel, Geometry, &Shards[NextShard])) return false;
	if (Part.DistantCells.Num() > MaximumWindowDistantCells ||
		Part.DistantCells.Num() > MaximumDistantCellCount() - MacroPage.DistantCells.Num())
	{ OutError = TEXT("Oversized: distant cells exceed admitted window capacity"); return false; }
	const FIntPoint Offset = Part.LocalMinCells / MacroPage.Step;
	CopyGrid(Part.Height, Part.Side, MacroPage.Height, MacroPage.Side, Offset);
	CopyGrid(Part.WaterHeight, Part.Side, MacroPage.WaterHeight, MacroPage.Side, Offset);
	CopyGrid(Part.RiverWetMask, Part.Side, MacroPage.RiverWetMask, MacroPage.Side, Offset);
	CopyGrid(Part.WaterKind, Part.Side, MacroPage.WaterKind, MacroPage.Side, Offset);
	CopyGrid(Part.SurfaceStates, Part.Side, MacroPage.SurfaceStates, MacroPage.Side, Offset);
	CopyGrid(Part.ForestCoverage, Part.Side, MacroPage.ForestCoverage, MacroPage.Side, Offset);
	MacroPage.Revision = FMath::Max(MacroPage.Revision, Part.Revision);
	MacroPage.DistantCells.Append(Part.DistantCells);
	if (++NextShard == Shards.Num())
	{
		if (bClipped)
		{
			MacroPage.SampledShards = MoveTemp(Shards);
			MacroPage.UnsampledColumns = MoveTemp(UnsampledColumns);
		}
		OutData = MoveTemp(MacroPage);
		bOutComplete = true;
	}
	return true;
}
