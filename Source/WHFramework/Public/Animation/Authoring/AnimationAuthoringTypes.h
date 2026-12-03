#pragma once

#include "CoreMinimal.h"
#include "AnimationAuthoringTypes.generated.h"

UENUM()
enum class EAnimationAuthoringInterpolation : uint8
{
	None = 0,
	Step,
	Linear,
	Smooth,
	CubicHermite
};

UENUM()
enum class EAnimationAuthoringLayerBlend : uint8
{
	None = 0,
	Override,
	Additive
};

UENUM()
enum class EAnimationAuthoringConstraint : uint8
{
	None = 0,
	Position,
	LookAt
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringBone
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FGuid Parent;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
	FRotator MinimumRotation = FRotator(-180.0, -180.0, -180.0);

	UPROPERTY(EditAnywhere)
	FRotator MaximumRotation = FRotator(180.0, 180.0, 180.0);

	UPROPERTY(EditAnywhere)
	bool bLimitRotation = false;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringKey
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	int32 Frame = 0;

	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
	EAnimationAuthoringInterpolation Interpolation = EAnimationAuthoringInterpolation::Linear;

	// Derivatives per frame. Rotation components are Roll, Pitch, Yaw degrees/frame.
	UPROPERTY(EditAnywhere)
	FVector ArriveTranslationTangent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector LeaveTranslationTangent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector ArriveScaleTangent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector LeaveScaleTangent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector ArriveRotationTangent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector LeaveRotationTangent = FVector::ZeroVector;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringTrack
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringKey> Keys;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringLayer
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	EAnimationAuthoringLayerBlend Blend = EAnimationAuthoringLayerBlend::Override;

	UPROPERTY(EditAnywhere, meta = (ClampMin = "0", ClampMax = "1"))
	float Weight = 1.0f;

	UPROPERTY(EditAnywhere)
	bool bMuted = false;

	UPROPERTY(EditAnywhere)
	bool bSolo = false;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;

	// Empty mask means every authored track. Additive values are relative to rig reference.
	UPROPERTY(EditAnywhere)
	TArray<FGuid> BoneMask;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringTrack> Tracks;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringContact
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	EAnimationAuthoringConstraint Type = EAnimationAuthoringConstraint::Position;

	UPROPERTY(EditAnywhere)
	FVector TargetCm = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector LocalAxis = FVector::ForwardVector;

	UPROPERTY(EditAnywhere)
	int32 ChainLength = 2;

	UPROPERTY(EditAnywhere)
	int32 StartFrame = 0;

	UPROPERTY(EditAnywhere)
	int32 EndFrame = 30;

	UPROPERTY(EditAnywhere)
	float Weight = 1.0f;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringMarker
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	int32 Frame = 0;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAuthoringClip
{
	GENERATED_BODY()

	bool Serialize(FArchive& Archive);

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	int32 FrameRate = 30;

	// 帧区间为 [0, NumFrames]，最后一帧明确保存循环端点。
	UPROPERTY(EditAnywhere)
	int32 NumFrames = 30;

	UPROPERTY(EditAnywhere)
	bool bLoop = true;

	UPROPERTY(EditAnywhere)
	bool bRootMotion = false;

	UPROPERTY(EditAnywhere)
	bool bIncludeInBuild = true;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringTrack> Tracks;

	// Bottom to top; editing a layer never destructively rewrites the base tracks.
	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringLayer> Layers;

	UPROPERTY(EditAnywhere)
	bool bUsePlaybackRange = false;

	UPROPERTY(EditAnywhere)
	int32 PlaybackStartFrame = 0;

	UPROPERTY(EditAnywhere)
	int32 PlaybackEndFrame = 30;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringContact> Contacts;

	// 仅表现通知；命中、伤害、取消窗口继续由项目能力数据拥有。
	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringMarker> Markers;
};

template <>
struct TStructOpsTypeTraits<FAnimationAuthoringClip> : TStructOpsTypeTraitsBase2<FAnimationAuthoringClip>
{
	enum
	{
		WithSerializer = true
	};
};
