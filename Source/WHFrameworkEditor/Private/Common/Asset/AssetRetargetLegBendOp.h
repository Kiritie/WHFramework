#pragma once

#include "Retargeter/IKRetargetOps.h"
#include "AssetRetargetLegBendOp.generated.h"

USTRUCT()
struct FAssetRetargetLegBendSettings : public FIKRetargetOpSettingsBase
{
	GENERATED_BODY()

	virtual void CopySettingsAtRuntime(const FIKRetargetOpSettingsBase* InSettingsToCopyFrom) override;
};

USTRUCT(meta = (DisplayName = "Transfer Leg Bend"))
struct FAssetRetargetLegBendOp : public FIKRetargetOpBase
{
	GENERATED_BODY()

	virtual bool Initialize(const FIKRetargetProcessor& Processor, const FRetargetSkeleton& SourceSkeleton,
		const FTargetSkeleton& TargetSkeleton, const FIKRetargetOpBase* ParentOp, FIKRigLogger& Log) override;
	virtual void Run(FIKRetargetProcessor& Processor, double DeltaTime, const TArray<FTransform>& SourcePose,
		TArray<FTransform>& TargetPose) override;
	virtual const UIKRigDefinition* GetCustomTargetIKRig() const override;
	virtual void OnAddedToStack(const UIKRetargeter* Retargeter, const FIKRetargetOpBase* ParentOp) override;
	virtual void OnAssignIKRig(ERetargetSourceOrTarget Side, const UIKRigDefinition* Rig, const FIKRetargetOpBase* ParentOp) override;
	virtual FIKRetargetOpSettingsBase* GetSettings() override;
	virtual const UScriptStruct* GetSettingsType() const override;
	virtual const UScriptStruct* GetType() const override;

private:
	struct FLeg
	{
		TArray<int32> SourceBones;
		TArray<int32> TargetBones;
		TArray<int32> RotatedBones;
	};

	FLeg Legs[2];

	UPROPERTY()
	TObjectPtr<const UIKRigDefinition> TargetRig;

	UPROPERTY()
	FAssetRetargetLegBendSettings Settings;
};
