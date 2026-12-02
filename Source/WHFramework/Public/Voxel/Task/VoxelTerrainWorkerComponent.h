#pragma once

#include "CoreMinimal.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyChannelPlan.h"

struct FVoxelGenerationRecipe;
struct FVoxelHydrologyRegionKey;
struct FVoxelHydrologyRiverComponent;
struct FVoxelHydrologyPlan;

/** One instance per worker service. Concurrent requests share the immutable facts for their world. */
class WHFRAMEWORK_API FVoxelTerrainWorkerComponent
{
public:
	bool Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel = nullptr);
	bool GetTopology(uint64 RecipeHash, uint64 Epoch, uint64 Generation, TConstArrayView<uint8> Recipe,
		const FVoxelHydrologyRegionKey& Key, TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe>& Out,
		FString& Error, const TAtomic<bool>* Cancel);
	static bool Request(const FVoxelGenerationRecipe& Recipe, const FVoxelHydrologyRegionKey& Key,
		EVoxelHydrologyChannelDetail Detail, uint64 WorldEpoch, uint64 Generation,
		FVoxelHydrologyRiverComponent& OutResult, FString& Error, const TAtomic<bool>* Cancel);

private:
	struct FWorld;
	TSharedPtr<FWorld, ESPMode::ThreadSafe> ResolveWorld(uint64 RecipeHash, uint64 Epoch, uint64 Generation,
		TConstArrayView<uint8> Recipe, FString& Error);
	static bool SerializeBody(FArchive& Ar, FVoxelHydrologyRiverComponent& Component, FString& Error, const TAtomic<bool>* Cancel);
	FCriticalSection WorldMutex;
	TSharedPtr<FWorld, ESPMode::ThreadSafe> World;
};
