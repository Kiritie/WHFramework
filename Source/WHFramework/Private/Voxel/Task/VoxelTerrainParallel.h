#pragma once

#include "CoreMinimal.h"

namespace VoxelTerrainParallel
{
	// Body writes disjoint ranges of preallocated storage and must not require caller-local state.
	void ForRanges(int32 Count, int32 MinimumBatch, TFunctionRef<void(int32, int32)> Body);
}
