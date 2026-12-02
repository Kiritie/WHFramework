#pragma once

#include "Voxel/Task/VoxelTerrainWorkerProcess.h"

#if WITH_EDITOR
class WHFRAMEWORK_API FVoxelWorkerCpuBenchmark final : public IVoxelTerrainWorkerOperation
{
public:
	virtual FName OperationName() const override { return TEXT("SyntheticCpu"); }
	virtual bool Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel) override;
	static void Schedule(TSharedPtr<class FQueuedThreadPool> Pool);
};
#endif
