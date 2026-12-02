#pragma once

#include "CoreMinimal.h"

class FVoxelTerrainWorkerComponent;
struct FVoxelGenerationRecipe;
struct FVoxelHydrologyRegionKey;
struct FVoxelHydrologyPlan;

/** Immutable topology job payload and result used by both ends of the terrain worker transport. */
class WHFRAMEWORK_API FVoxelTerrainWorkerTopology
{
public:
	static bool EncodeRequest(const FVoxelGenerationRecipe& InRecipe, const FVoxelHydrologyRegionKey& InKey,
		uint64 Epoch, uint64 Generation, TArray<uint8>& OutRequest, FString& OutError);
	static bool Execute(FVoxelTerrainWorkerComponent& Service, TConstArrayView<uint8> InRequest, TArray<uint8>& OutResponse,
		FString& OutError, const TAtomic<bool>* InCancel = nullptr);
	static bool DecodeResult(TConstArrayView<uint8> InResponse, const FVoxelGenerationRecipe& InExpectedRecipe,
		const FVoxelHydrologyRegionKey& InExpectedKey, uint64 Epoch, uint64 Generation, FVoxelHydrologyPlan& OutPlan,
		FString& OutError, const TAtomic<bool>* InCancel = nullptr);
};
