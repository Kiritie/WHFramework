#pragma once

#include "CoreMinimal.h"
#include "Animation/Authoring/AnimationAuthoringTypes.h"

struct WHFRAMEWORK_API FAnimationAuthoringRig
{
	TArray<FAnimationAuthoringBone> Bones;
	TArray<int32> Parents;
	TArray<int32> Order;
	TMap<FGuid, int32> Indices;
};

class WHFRAMEWORK_API FAnimationAuthoring
{
public:
	static FAnimationAuthoringClip MakeReferenceClip(const TArray<FAnimationAuthoringBone>& InBones);
	static bool CompileRig(const TArray<FAnimationAuthoringBone>& InBones, FAnimationAuthoringRig& OutRig, FString& OutError);
	static bool Validate(const TArray<FAnimationAuthoringBone>& InBones, const TArray<FAnimationAuthoringClip>& InClips, FString& OutError);
	// 连续采样复用已 CompileRig 的 rig 与已 Validate 的 clip，不在每个预览帧重新扫描源关键帧。
	static bool Evaluate(const FAnimationAuthoringRig& InRig, const FAnimationAuthoringClip* InClip, double InFrame, TArray<FTransform>& OutLocal, TArray<FTransform>& OutComponent, FString& OutError);
	static bool Evaluate(const TArray<FAnimationAuthoringBone>& InBones, const FAnimationAuthoringClip* InClip, double InFrame, TArray<FTransform>& OutLocal, TArray<FTransform>& OutComponent, FString& OutError);
	static bool MakeComponentPose(const TArray<FAnimationAuthoringBone>& InBones, const TArray<FTransform>& InLocal, TArray<FTransform>& OutComponent, FString& OutError);
	static bool SolvePosition(const TArray<FAnimationAuthoringBone>& InBones, const FGuid& InEffector, int32 InChainLength, const FVector& InTargetCm, float InWeight, TArray<FTransform>& InOutLocal, FString& OutError);
	static bool SetKey(FAnimationAuthoringClip& InOutClip, const FGuid& InBone, const FAnimationAuthoringKey& InKey, FString& OutError);
	static bool RemoveKey(FAnimationAuthoringClip& InOutClip, const FGuid& InBone, int32 InFrame, FString& OutError);
	static bool MoveKeys(FAnimationAuthoringClip& InOutClip, const FGuid& InBone, int32 InFirstFrame, int32 InLastFrame, int32 InOffset, bool bInCopy, FString& OutError, const FGuid& InLayer = FGuid());
	static bool Retime(FAnimationAuthoringClip& InOutClip, int32 InNumFrames, FString& OutError);
	static bool MirrorPose(const FAnimationAuthoringRig& InRig, const TMap<FGuid, FGuid>& InPairs, const TArray<FTransform>& InLocal, TArray<FTransform>& OutLocal, FString& OutError);
	static bool SetLayerKey(FAnimationAuthoringClip& InOutClip, const FGuid& InLayer, const FGuid& InBone, const FAnimationAuthoringKey& InKey, FString& OutError);
	static bool RemoveLayerKey(FAnimationAuthoringClip& InOutClip, const FGuid& InLayer, const FGuid& InBone, int32 InFrame, FString& OutError);
	static bool MoveLayerKeys(FAnimationAuthoringClip& InOutClip, const FGuid& InLayer, const FGuid& InBone, int32 InFirstFrame, int32 InLastFrame, int32 InOffset, bool bInCopy, FString& OutError);
	static bool SetPlaybackRange(FAnimationAuthoringClip& InOutClip, bool bInEnabled, int32 InStartFrame, int32 InEndFrame, FString& OutError);
	static double MapPlaybackFrame(const FAnimationAuthoringClip& InClip, double InFrame);
	static double AdvancePlayback(const FAnimationAuthoringClip& InClip, double InFrame, float InDeltaSeconds, float InPlaybackRate, bool& bInOutPlaying);
	static double GetPlaybackStartFrame(const FAnimationAuthoringClip& InClip, double InCurrentFrame);
	// Requires a validated, ordered track. Shared by the curve view and pose evaluator.
	static FTransform SampleTrack(const FAnimationAuthoringTrack& InTrack, double InFrame, const FTransform& InReference);
	static bool IsFiniteKey(const FAnimationAuthoringKey& InKey);
	static bool IsFiniteTransform(const FTransform& InTransform);

private:
	static void UpdateComponentPose(const FAnimationAuthoringRig& InRig, const TArray<FTransform>& InLocal, TArray<FTransform>& OutComponent);
	static void LimitRotation(const FAnimationAuthoringBone& InBone, FTransform& InOutLocal);
	static double SolvePosition(const FAnimationAuthoringRig& InRig, int32 InEffector, int32 InChainLength, const FVector& InTargetCm, float InWeight, TArray<FTransform>& InOutLocal);
};
