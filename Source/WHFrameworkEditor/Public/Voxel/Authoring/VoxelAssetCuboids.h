#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

/** Lossless conversion between legacy uniform cells and part-local voxel cuboids. */
class WHFRAMEWORKEDITOR_API FVoxelAssetCuboids
{
public:
	/** Compare computed boundaries at double precision without treating visible gaps as contact. */
	static bool SameBoundary(double A, double B)
	{
		return FMath::Abs(A - B) <= 1.7763568394002505e-15 * FMath::Max3(1.0, FMath::Abs(A), FMath::Abs(B));
	}
	static bool Overlaps(double AMin, double AMax, double BMin, double BMax)
	{
		return AMin < BMax && BMin < AMax && !SameBoundary(AMin, BMax) && !SameBoundary(BMin, AMax);
	}
	static bool PackLegacy(const FVoxelAssetPart& InPart, TArray<FVoxelAssetCuboid>& OutCuboids, FString& OutError);
	static bool ExpandToLegacy(const TArray<FVoxelAssetCuboid>& InCuboids, double InCellSizeCm,
		int32 InMaxCells, TArray<FVoxelAssetCell>& OutCells, FString& OutError);
	/** Remove an axis-aligned region without expanding the source voxel into grid cells. */
	static bool Subtract(const FVoxelAssetCuboid& InVoxel, const FBox& InRegion,
		TArray<FVoxelAssetCuboid>& OutVoxels, FString& OutError);
	/** Erase or repaint the occupied portion of a region; unoccupied space stays empty. */
	static bool EditRegion(const TArray<FVoxelAssetCuboid>& InVoxels, const FBox& InRegion,
		const FGuid* InPaintPalette, int32 InMaxVoxels, TArray<FVoxelAssetCuboid>& OutVoxels, FString& OutError,
		const TArray<FVoxelAssetWeight>* InWeights = nullptr);
	/** Merge face-adjacent voxels only when material, skin weights and cross section match exactly. */
	static void MergeAdjacent(TArray<FVoxelAssetCuboid>& InOutVoxels);
};
