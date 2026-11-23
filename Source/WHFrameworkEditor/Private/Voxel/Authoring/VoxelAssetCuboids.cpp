#include "Voxel/Authoring/VoxelAssetCuboids.h"

namespace
{
	bool SameContent(const FVoxelAssetCell& A, const FVoxelAssetCell& B)
	{
		if (A.Palette != B.Palette || A.Weights.Num() != B.Weights.Num()) return false;
		for (int32 Index = 0; Index < A.Weights.Num(); ++Index)
		{
			if (A.Weights[Index].Bone != B.Weights[Index].Bone || A.Weights[Index].Weight != B.Weights[Index].Weight) return false;
		}
		return true;
	}

	bool SameContent(const FVoxelAssetCuboid& A, const FVoxelAssetCuboid& B)
	{
		if (A.Palette != B.Palette || A.Weights.Num() != B.Weights.Num()) return false;
		for (int32 Index = 0; Index < A.Weights.Num(); ++Index)
		{
			if (A.Weights[Index].Bone != B.Weights[Index].Bone || A.Weights[Index].Weight != B.Weights[Index].Weight) return false;
		}
		return true;
	}
}

bool FVoxelAssetCuboids::PackLegacy(const FVoxelAssetPart& InPart, TArray<FVoxelAssetCuboid>& OutCuboids, FString& OutError)
{
	OutError.Reset();
	OutCuboids.Reset();
	if (!FMath::IsFinite(InPart.CellSizeCm) || InPart.CellSizeCm <= 0.0)
	{
		OutError = TEXT("Legacy voxel grid size must be positive and finite.");
		return false;
	}
	TMap<FIntVector, const FVoxelAssetCell*> Remaining;
	for (const FVoxelAssetCell& Cell : InPart.Cells)
	{
		if (Remaining.Contains(Cell.Position))
		{
			OutError = TEXT("Legacy voxel positions overlap.");
			return false;
		}
		Remaining.Add(Cell.Position, &Cell);
	}
	TArray<FIntVector> Positions;
	Remaining.GetKeys(Positions);
	Positions.Sort([](const FIntVector& A, const FIntVector& B)
	{
		return A.Z != B.Z ? A.Z < B.Z : A.Y != B.Y ? A.Y < B.Y : A.X < B.X;
	});
	for (const FIntVector& Origin : Positions)
	{
		const FVoxelAssetCell* const* Found = Remaining.Find(Origin);
		if (!Found) continue;
		const FVoxelAssetCell& Seed = **Found;
		auto Matches = [&](const FIntVector& Position)
		{
			const FVoxelAssetCell* const* Cell = Remaining.Find(Position);
			return Cell && SameContent(Seed, **Cell);
		};
		FIntVector Extent(1, 1, 1);
		while (Matches(Origin + FIntVector(Extent.X, 0, 0))) ++Extent.X;
		for (;; ++Extent.Y)
		{
			bool bComplete = true;
			for (int32 X = 0; X < Extent.X && bComplete; ++X) bComplete = Matches(Origin + FIntVector(X, Extent.Y, 0));
			if (!bComplete) break;
		}
		for (;; ++Extent.Z)
		{
			bool bComplete = true;
			for (int32 Y = 0; Y < Extent.Y && bComplete; ++Y)
				for (int32 X = 0; X < Extent.X && bComplete; ++X) bComplete = Matches(Origin + FIntVector(X, Y, Extent.Z));
			if (!bComplete) break;
		}
		FVoxelAssetCuboid& Cuboid = OutCuboids.AddDefaulted_GetRef();
		Cuboid.MinimumCm = FVector(Origin) * InPart.CellSizeCm;
		// Derive both faces from their grid coordinates. Multiplying the extent
		// independently can move a shared face through cancellation at negative coordinates.
		Cuboid.SizeCm = FVector(Origin + Extent) * InPart.CellSizeCm - Cuboid.MinimumCm;
		Cuboid.Palette = Seed.Palette;
		Cuboid.Weights = Seed.Weights;
		for (int32 Z = 0; Z < Extent.Z; ++Z)
			for (int32 Y = 0; Y < Extent.Y; ++Y)
				for (int32 X = 0; X < Extent.X; ++X) Remaining.Remove(Origin + FIntVector(X, Y, Z));
	}
	return true;
}

bool FVoxelAssetCuboids::ExpandToLegacy(const TArray<FVoxelAssetCuboid>& InCuboids, double InCellSizeCm,
	int32 InMaxCells, TArray<FVoxelAssetCell>& OutCells, FString& OutError)
{
	OutError.Reset();
	OutCells.Reset();
	if (!FMath::IsFinite(InCellSizeCm) || InCellSizeCm <= 0.0 || InMaxCells < 0)
	{
		OutError = TEXT("Legacy voxel grid size or cell limit is invalid.");
		return false;
	}
	TSet<FIntVector> Occupied;
	for (const FVoxelAssetCuboid& Cuboid : InCuboids)
	{
		if (Cuboid.MinimumCm.ContainsNaN() || Cuboid.SizeCm.ContainsNaN() || Cuboid.SizeCm.GetMin() <= 0.0)
		{
			OutError = TEXT("Voxel cuboid bounds are invalid.");
			return false;
		}
		const FVector GridMin = Cuboid.MinimumCm / InCellSizeCm;
		const FVector GridSize = Cuboid.SizeCm / InCellSizeCm;
		FIntVector Origin, Extent;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (FMath::Abs(GridMin[Axis]) > 4096.0 || GridSize[Axis] > 8193.0 ||
				!FMath::IsNearlyEqual(GridMin[Axis], FMath::RoundToDouble(GridMin[Axis]), 1.e-6) ||
				!FMath::IsNearlyEqual(GridSize[Axis], FMath::RoundToDouble(GridSize[Axis]), 1.e-6))
			{
				OutError = TEXT("Voxel cuboid does not align with the legacy grid.");
				return false;
			}
			Origin[Axis] = FMath::RoundToInt(GridMin[Axis]);
			Extent[Axis] = FMath::RoundToInt(GridSize[Axis]);
			if (Extent[Axis] <= 0 || int64(Origin[Axis]) + Extent[Axis] - 1 > 4096)
			{
				OutError = TEXT("Voxel cuboid exceeds legacy coordinate limits.");
				return false;
			}
		}
		if (int64(Extent.X) * Extent.Y * Extent.Z > int64(InMaxCells) - OutCells.Num())
		{
			OutError = TEXT("Voxel cuboids exceed the legacy cell limit.");
			return false;
		}
		for (int32 Z = 0; Z < Extent.Z; ++Z)
			for (int32 Y = 0; Y < Extent.Y; ++Y)
				for (int32 X = 0; X < Extent.X; ++X)
				{
					const FIntVector Position = Origin + FIntVector(X, Y, Z);
					if (Occupied.Contains(Position))
					{
						OutError = TEXT("Voxel cuboids overlap.");
						return false;
					}
					Occupied.Add(Position);
					FVoxelAssetCell& Cell = OutCells.AddDefaulted_GetRef();
					Cell.Position = Position;
					Cell.Palette = Cuboid.Palette;
					Cell.Weights = Cuboid.Weights;
				}
	}
	return true;
}

bool FVoxelAssetCuboids::Subtract(const FVoxelAssetCuboid& InVoxel, const FBox& InRegion,
	TArray<FVoxelAssetCuboid>& OutVoxels, FString& OutError)
{
	OutVoxels.Reset();
	OutError.Reset();
	if (InVoxel.MinimumCm.ContainsNaN() || InVoxel.SizeCm.ContainsNaN() || InVoxel.SizeCm.GetMin() <= 0.0 ||
		!InRegion.IsValid || InRegion.Min.ContainsNaN() || InRegion.Max.ContainsNaN() ||
		(InRegion.Max - InRegion.Min).GetMin() <= 0.0)
	{
		OutError = TEXT("Voxel or edit region has invalid bounds.");
		return false;
	}
	FVector Min = InVoxel.MinimumCm;
	FVector Max = Min + InVoxel.SizeCm;
	const FVector CutMin = Min.ComponentMax(InRegion.Min);
	const FVector CutMax = Max.ComponentMin(InRegion.Max);
	if ((CutMax - CutMin).GetMin() <= 0.0)
	{
		OutVoxels.Add(InVoxel);
		return true;
	}
	auto AddSlice = [&](const FVector& SliceMin, const FVector& SliceMax)
	{
		FVoxelAssetCuboid& Slice = OutVoxels.Add_GetRef(InVoxel);
		Slice.MinimumCm = SliceMin;
		Slice.SizeCm = SliceMax - SliceMin;
	};
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		if (Min[Axis] < CutMin[Axis])
		{
			FVector SliceMax = Max;
			SliceMax[Axis] = CutMin[Axis];
			AddSlice(Min, SliceMax);
			Min[Axis] = CutMin[Axis];
		}
		if (Max[Axis] > CutMax[Axis])
		{
			FVector SliceMin = Min;
			SliceMin[Axis] = CutMax[Axis];
			AddSlice(SliceMin, Max);
			Max[Axis] = CutMax[Axis];
		}
	}
	return true;
}

bool FVoxelAssetCuboids::EditRegion(const TArray<FVoxelAssetCuboid>& InVoxels, const FBox& InRegion,
	const FGuid* InPaintPalette, int32 InMaxVoxels, TArray<FVoxelAssetCuboid>& OutVoxels, FString& OutError,
	const TArray<FVoxelAssetWeight>* InWeights)
{
	OutError.Reset();
	if (!InRegion.IsValid || InRegion.Min.ContainsNaN() || InRegion.Max.ContainsNaN() ||
		(InRegion.Max - InRegion.Min).GetMin() <= 0.0 || InMaxVoxels < 0 ||
		(InPaintPalette && !InPaintPalette->IsValid()))
	{
		OutError = TEXT("Voxel edit region, palette or limit is invalid.");
		return false;
	}
	TArray<FVoxelAssetCuboid> Candidate;
	for (const FVoxelAssetCuboid& Voxel : InVoxels)
	{
		TArray<FVoxelAssetCuboid> Outside;
		if (!Subtract(Voxel, InRegion, Outside, OutError)) return false;
		Candidate.Append(MoveTemp(Outside));
		if (InPaintPalette || InWeights)
		{
			const FVector Minimum = Voxel.MinimumCm.ComponentMax(InRegion.Min);
			const FVector Maximum = (Voxel.MinimumCm + Voxel.SizeCm).ComponentMin(InRegion.Max);
			if ((Maximum - Minimum).GetMin() > 0.0)
			{
				FVoxelAssetCuboid& Painted = Candidate.Add_GetRef(Voxel);
				Painted.MinimumCm = Minimum;
				Painted.SizeCm = Maximum - Minimum;
				if (InPaintPalette) Painted.Palette = *InPaintPalette;
				if (InWeights) Painted.Weights = *InWeights;
			}
		}
		if (Candidate.Num() > InMaxVoxels)
		{
			OutError = TEXT("Voxel edit exceeds the voxel limit.");
			return false;
		}
	}
	OutVoxels = MoveTemp(Candidate);
	return true;
}

void FVoxelAssetCuboids::MergeAdjacent(TArray<FVoxelAssetCuboid>& InOutVoxels)
{
	bool bChanged;
	do
	{
		bChanged = false;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int32 U = (Axis + 1) % 3;
			const int32 V = (Axis + 2) % 3;
			InOutVoxels.Sort([Axis, U, V](const FVoxelAssetCuboid& A, const FVoxelAssetCuboid& B)
			{
				if (A.MinimumCm[U] != B.MinimumCm[U]) return A.MinimumCm[U] < B.MinimumCm[U];
				if (A.MinimumCm[V] != B.MinimumCm[V]) return A.MinimumCm[V] < B.MinimumCm[V];
				if (A.SizeCm[U] != B.SizeCm[U]) return A.SizeCm[U] < B.SizeCm[U];
				if (A.SizeCm[V] != B.SizeCm[V]) return A.SizeCm[V] < B.SizeCm[V];
				return A.MinimumCm[Axis] < B.MinimumCm[Axis];
			});
			TArray<FVoxelAssetCuboid> Merged;
			Merged.Reserve(InOutVoxels.Num());
			for (const FVoxelAssetCuboid& Voxel : InOutVoxels)
			{
				if (!Merged.IsEmpty())
				{
					FVoxelAssetCuboid& Previous = Merged.Last();
					if (Previous.MinimumCm[U] == Voxel.MinimumCm[U] && Previous.MinimumCm[V] == Voxel.MinimumCm[V] &&
						Previous.SizeCm[U] == Voxel.SizeCm[U] && Previous.SizeCm[V] == Voxel.SizeCm[V] &&
						SameBoundary(Previous.MinimumCm[Axis] + Previous.SizeCm[Axis], Voxel.MinimumCm[Axis]) && SameContent(Previous, Voxel))
					{
						Previous.SizeCm[Axis] = Voxel.MinimumCm[Axis] + Voxel.SizeCm[Axis] - Previous.MinimumCm[Axis];
						bChanged = true;
						continue;
					}
				}
				Merged.Add(Voxel);
			}
			InOutVoxels = MoveTemp(Merged);
		}
	} while (bChanged);
}
