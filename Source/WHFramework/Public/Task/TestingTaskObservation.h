#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UWorld;

/** 从玩家可见的任务运行状态生成只读快照。 */
struct WHFRAMEWORK_API FTestingTaskObservation
{
	static TSharedRef<FJsonObject> Capture(UWorld& World, const FGuid& PlayerId);
};
