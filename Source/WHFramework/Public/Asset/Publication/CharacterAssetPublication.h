#pragma once

#include "CoreMinimal.h"
#include "CharacterAssetPublication.generated.h"

class UAnimBlueprint;
class UAnimationAsset;
class UAnimMontage;
class UAnimSequence;

USTRUCT()
struct WHFRAMEWORK_API FAnimationAssetPublicationRetargetSource
{
	GENERATED_BODY()

	static FString GetOutputSuffix(const FSoftObjectPath& Source);
	static FName MakeIdentity(const FSoftObjectPath& Source, const FString& RelativePath);

	// Internal output identity; callers do not need to connect entries by name.
	UPROPERTY()
	FName Name;

	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UAnimSequence> Source;

	/** 相对于动画发布目录的子路径。 */
	UPROPERTY(EditAnywhere)
	FString RelativePath;

	/** Target rig chains to solve with limb IK while retargeting this animation. */
	UPROPERTY(EditAnywhere)
	TArray<FName> IKChains;

	/** 重定向后骨盆在角色空间的垂直修正，单位为厘米。 */
	UPROPERTY(EditAnywhere)
	float PelvisHeightOffset = 0.f;

	/** Optional per-frame vertical corrections applied after retargeting, in centimeters. */
	UPROPERTY(EditAnywhere, AdvancedDisplay)
	TArray<float> PelvisFrameOffsets;
};

UENUM()
enum class EAnimationAssetPublicationSourceType : uint8
{
	Clip = 0,
	Asset,
	Retarget
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAssetPublicationSource
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	EAnimationAssetPublicationSourceType Type = EAnimationAssetPublicationSourceType::Clip;

	UPROPERTY(EditAnywhere, meta = (EditCondition = "Type == EAnimationAssetPublicationSourceType::Clip", EditConditionHides))
	FGuid Clip;

	UPROPERTY(EditAnywhere, meta = (EditCondition = "Type == EAnimationAssetPublicationSourceType::Asset", EditConditionHides))
	TSoftObjectPtr<UAnimationAsset> Asset;

	UPROPERTY(EditAnywhere, meta = (EditCondition = "Type == EAnimationAssetPublicationSourceType::Retarget", EditConditionHides))
	FAnimationAssetPublicationRetargetSource Retarget;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAssetPublicationBlendSample
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FAnimationAssetPublicationSource Source;

	// Legacy fields retained for migration of saved publication settings.
	UPROPERTY()
	FGuid Clip;

	UPROPERTY()
	TSoftObjectPtr<UAnimationAsset> AnimationAsset;

	UPROPERTY()
	FName RetargetAnimation;

	UPROPERTY(EditAnywhere)
	FVector2D Position = FVector2D::ZeroVector;
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAssetPublicationBinding
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FAnimationAssetPublicationSource Source;

	// Legacy fields retained for migration of saved publication settings.
	UPROPERTY()
	FGuid Clip;

	UPROPERTY()
	TSoftObjectPtr<UAnimationAsset> AnimationAsset;

	UPROPERTY()
	FName RetargetAnimation;

	// Optional authored montage supplying sections and notifications for a retargeted sequence.
	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UAnimMontage> MontageTemplate;

	UPROPERTY(EditAnywhere)
	bool bOnlyIfMissing = false;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAssetPublicationBlendSample> BlendSamples;

	UPROPERTY(EditAnywhere)
	float XScale = 1.f;

	UPROPERTY(EditAnywhere)
	float YScale = 1.f;

	UPROPERTY(EditAnywhere)
	bool bLoop = true;

	UPROPERTY(EditAnywhere)
	FVector2D AxisMinimum = FVector2D::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector2D AxisMaximum = FVector2D(1.0, 1.0);
};

USTRUCT()
struct WHFRAMEWORK_API FAnimationAssetPublicationRetargetOptions
{
	GENERATED_BODY()

	// 重定向在发布阶段执行，动画来源配置直接选择需要重定向的序列。
	UPROPERTY(EditAnywhere, meta=(AllowedClasses="/Script/IKRig.IKRigDefinition"))
	TSoftObjectPtr<UObject> RetargetRig;

	// Source rig for a Build-generated retargeter; configured only when publishing animations.
	UPROPERTY(EditAnywhere, meta=(AllowedClasses="/Script/IKRig.IKRigDefinition"))
	TSoftObjectPtr<UObject> RetargetSourceRig;

	UPROPERTY(EditAnywhere, meta=(AllowedClasses="/Script/IKRig.IKRetargeter"))
	TSoftObjectPtr<UObject> Retargeter;

	UPROPERTY()
	TArray<FAnimationAssetPublicationRetargetSource> RetargetAnimations;

	void MigrateAnimationSources(TArrayView<FAnimationAssetPublicationBinding*> Bindings);
	bool PrepareAnimationSources(TArrayView<FAnimationAssetPublicationBinding*> Bindings,
		TFunctionRef<bool(const FSoftObjectPath&, EAnimationAssetPublicationSourceType, FString&)> ValidateReference, FString& OutError);
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterAssetPublicationOptions
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UAnimBlueprint> LocomotionTemplate;

	UPROPERTY(EditAnywhere)
	FName UpperBodyRoot;

	UPROPERTY(EditAnywhere)
	float CapsuleRadius = 25.0f;

	UPROPERTY(EditAnywhere)
	float CapsuleHalfHeight = 75.0f;

	UPROPERTY(EditAnywhere)
	bool bPreserveAnimationConfiguration = true;

	// Use the target's published profile while keeping its authored bindings available for later edits.
	UPROPERTY(EditAnywhere)
	bool bUsePublishedAnimationProfile = false;
};
