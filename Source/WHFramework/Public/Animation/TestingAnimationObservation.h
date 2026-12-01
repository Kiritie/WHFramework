#pragma once

#include "CoreMinimal.h"

class FJsonValue;
class USkeletalMeshComponent;

/** 游戏线程上的动画实例、蒙太奇和动画图播放器快照。 */
struct WHFRAMEWORK_API FTestingAnimationObservation
{
	static TArray<TSharedPtr<FJsonValue>> Capture(USkeletalMeshComponent* Mesh);
};
