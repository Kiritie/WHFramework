#pragma once

#include "Commandlets/Commandlet.h"
#include "VoxelTerrainWorkerCommandlet.generated.h"

UCLASS(meta=(DisplayName="Voxel Independent Worker"))
class UVoxelTerrainWorkerCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UVoxelTerrainWorkerCommandlet();
	virtual int32 Main(const FString& Parameters) override;
};
