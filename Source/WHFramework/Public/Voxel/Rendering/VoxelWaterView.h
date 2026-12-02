#pragma once

#include "CoreMinimal.h"
#include "Voxel/Rendering/VoxelSurfaceProxy.h"

enum class EVoxelWaterKind : uint8
{
	None = 0,
	River,
	Lake,
	Ocean,
	Edited
};

struct WHFRAMEWORK_API FVoxelWaterSurfaceTileData
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
	FVoxelSurfaceTileKey Key;
	uint64 Revision = 0;
	int32 Side = 0;
	int32 Step = 0;
	TArray<int32> GroundZ;
	TArray<int32> WaterZ;
	TArray<uint64> RiverWetMask;
	TArray<uint8> WaterKind;
};

class WHFRAMEWORK_API FVoxelWaterViewBuilder
{
public:
	static bool BuildKindGrid(
		const FVoxelSurfaceTileData& InSurface,
		TArray<uint8>& OutKinds,
		FString& OutError);

	bool Build(
		const FVoxelSurfaceTileData& InSurface,
		FVoxelWaterSurfaceTileData& OutWater,
		FString& OutError) const;
};
