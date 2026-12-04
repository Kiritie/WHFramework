#pragma once

#include "CoreMinimal.h"
#include "Voxel/Rendering/VoxelMacroTerrain.h"

class WHFRAMEWORK_API FVoxelHeightfieldPageBuild
{
public:
	// 请求范围使用世界体素坐标。空数组保留完整页路径。
	bool Initialize(const FVoxelTerrainGeometry& InGeometry, FString& OutError,
		TConstArrayView<FIntRect> InRequestedColumns = {});
	bool Advance(const FVoxelSurfaceProxyBuilder& InBuilder, FVoxelSurfaceTileData& OutData,
		bool& bOutComplete, FString& OutError, const TAtomic<bool>* InCancel);
	bool Advance(const FVoxelMacroTerrainBuilder& InBuilder, FVoxelMacroTileData& OutData,
		bool& bOutComplete, FString& OutError, const TAtomic<bool>* InCancel);
	uint64 MaximumRetainedBytes() const;
	uint64 MaximumDistantBytes() const;

private:
	int32 MaximumDistantCellCount() const;

	FVoxelTerrainGeometry Geometry;
	TArray<FVoxelTerrainBuildShard> Shards;
	TArray<FIntRect> UnsampledColumns;
	FVoxelSurfaceTileData SurfacePage;
	FVoxelMacroTileData MacroPage;
	uint64 ShardBytes = 0;
	bool bAllocated = false;
	bool bClipped = false;
	int32 NextShard = 0;
};
