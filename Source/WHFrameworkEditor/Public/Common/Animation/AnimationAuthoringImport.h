#pragma once

#include "CoreMinimal.h"
#include "Common/Animation/AnimationAuthoringTypes.h"

class UAnimSequence;
class USkeleton;

class WHFRAMEWORKEDITOR_API FAnimationAuthoringImport
{
public:
	static bool ImportSkeleton(const USkeleton& InSkeleton, TArray<FAnimationAuthoringBone>& OutBones, FString& OutError);
	static bool ImportSequence(const UAnimSequence& InSequence, const TArray<FAnimationAuthoringBone>& InBones, FAnimationAuthoringClip& OutClip, FString& OutError);
};
