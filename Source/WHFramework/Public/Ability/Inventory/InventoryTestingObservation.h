#pragma once

#include "CoreMinimal.h"

class FJsonObject;
struct FInventorySnapshot;

/** 将库存模块的同步视图投影为可观察数据。 */
struct WHFRAMEWORK_API FInventoryTestingObservation
{
	static TSharedRef<FJsonObject> Capture(const FInventorySnapshot& Snapshot);
};
