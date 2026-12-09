#include "Common/Asset/AssetRetargetLegBendOp.h"
#include "Retargeter/IKRetargetProcessor.h"
#include "Retargeter/IKRetargeter.h"

namespace
{
	struct FLegBend
	{
		FVector Axis;
		FVector Direction;
		FVector Side;
		FVector Forward;
		double Weight = 0.0;

		FLegBend(const TArray<FTransform>& Pose, const TArray<int32>& Bones, const FVector& BodySide)
		{
			const FVector Hip = Pose[Bones[0]].GetLocation();
			const FVector Knee = Pose[Bones[1]].GetLocation() - Hip;
			const FVector Ankle = Pose[Bones[2]].GetLocation() - Hip;
			Axis = Ankle.GetSafeNormal();
			const FVector ProjectedBend = FVector::VectorPlaneProject(Knee, Axis);
			const FVector ProjectedSide = FVector::VectorPlaneProject(BodySide, Axis);
			Direction = ProjectedBend.GetSafeNormal();
			Side = ProjectedSide.GetSafeNormal();
			Forward = FVector::CrossProduct(Side, Axis);
			const double LegLength = Knee.Size() + (Ankle - Knee).Size();
			// 接近伸直时屈膝方向不稳定。侧踢接近身体横轴时，横轴也无法作为弯曲参照。
			const double BendRatio = LegLength > UE_SMALL_NUMBER ? ProjectedBend.Size() / LegLength : 0.0;
			Weight = FMath::SmoothStep(0.005, 0.02, BendRatio) * FMath::SmoothStep(0.05, 0.2, ProjectedSide.Size());
		}
	};

	FVector GetLegBendBodySide(const FVector& LeftHip, const FVector& RightHip)
	{
		return FVector::VectorPlaneProject(LeftHip - RightHip, FVector::UpVector).GetSafeNormal();
	}
}

void FAssetRetargetLegBendSettings::CopySettingsAtRuntime(const FIKRetargetOpSettingsBase* InSettingsToCopyFrom)
{
	FIKRetargetOpBase::CopyStructProperties(StaticStruct(), InSettingsToCopyFrom, this, {});
}

bool FAssetRetargetLegBendOp::Initialize(const FIKRetargetProcessor& Processor, const FRetargetSkeleton& SourceSkeleton,
	const FTargetSkeleton& TargetSkeleton, const FIKRetargetOpBase* ParentOp, FIKRigLogger& Log)
{
	bIsInitialized = false;
	const FRetargeterBoneChains& Chains = Processor.GetBoneChains();
	const FName Names[] = {TEXT("LeftLeg"), TEXT("RightLeg")};
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Names); ++Index)
	{
		const FResolvedBoneChain* Source = Chains.GetResolvedBoneChainByName(Names[Index], ERetargetSourceOrTarget::Source);
		const FResolvedBoneChain* Target = Chains.GetResolvedBoneChainByName(Names[Index], ERetargetSourceOrTarget::Target, TargetRig);
		if (!Source || !Target || Source->BoneIndices.Num() != 3 || Target->BoneIndices.Num() != 3)
		{
			return false;
		}

		FLeg& Leg = Legs[Index];
		Leg.SourceBones = Source->BoneIndices;
		Leg.TargetBones = Target->BoneIndices;
		Leg.RotatedBones.Reset();
		const int32 Hip = Leg.TargetBones[0];
		const int32 Ankle = Leg.TargetBones[2];
		TargetSkeleton.GetChildrenIndicesRecursive(Hip, Leg.RotatedBones);
		Leg.RotatedBones.RemoveAll([&TargetSkeleton, Ankle](const int32 Bone)
		{
			return Bone == Ankle || TargetSkeleton.IsParentOf(Ankle, Bone);
		});
		Leg.RotatedBones.Add(Hip);
	}
	bIsInitialized = true;
	return true;
}

void FAssetRetargetLegBendOp::Run(FIKRetargetProcessor& Processor, double DeltaTime, const TArray<FTransform>& SourcePose,
	TArray<FTransform>& TargetPose)
{
	const FVector SourceSide = GetLegBendBodySide(SourcePose[Legs[0].SourceBones[0]].GetLocation(),
		SourcePose[Legs[1].SourceBones[0]].GetLocation());
	const FVector TargetSide = GetLegBendBodySide(TargetPose[Legs[0].TargetBones[0]].GetLocation(),
		TargetPose[Legs[1].TargetBones[0]].GetLocation());
	for (const FLeg& Leg : Legs)
	{
		const FLegBend Source(SourcePose, Leg.SourceBones, SourceSide);
		const FLegBend Target(TargetPose, Leg.TargetBones, TargetSide);
		const double Weight = Source.Weight * Target.Weight;
		if (Weight <= UE_SMALL_NUMBER)
		{
			continue;
		}

		const FVector Desired = Target.Forward * FVector::DotProduct(Source.Direction, Source.Forward) +
			Target.Side * FVector::DotProduct(Source.Direction, Source.Side);
		const double Correction = FMath::Atan2(FVector::DotProduct(Target.Axis, FVector::CrossProduct(Target.Direction, Desired)),
			FVector::DotProduct(Target.Direction, Desired));
		const FQuat Rotation(Target.Axis, Correction * Weight);
		const FVector Hip = TargetPose[Leg.TargetBones[0]].GetLocation();
		// 绕髋踝轴转动大腿和小腿，保留 IK 已经解出的脚部变换。
		for (const int32 Bone : Leg.RotatedBones)
		{
			FTransform& Transform = TargetPose[Bone];
			Transform.SetLocation(Hip + Rotation.RotateVector(Transform.GetLocation() - Hip));
			Transform.SetRotation((Rotation * Transform.GetRotation()).GetNormalized());
		}
	}
}

const UIKRigDefinition* FAssetRetargetLegBendOp::GetCustomTargetIKRig() const
{
	return TargetRig;
}

void FAssetRetargetLegBendOp::OnAddedToStack(const UIKRetargeter* Retargeter, const FIKRetargetOpBase* ParentOp)
{
	TargetRig = Retargeter->GetIKRig(ERetargetSourceOrTarget::Target);
}

void FAssetRetargetLegBendOp::OnAssignIKRig(ERetargetSourceOrTarget Side, const UIKRigDefinition* Rig, const FIKRetargetOpBase* ParentOp)
{
	if (Side == ERetargetSourceOrTarget::Target)
	{
		TargetRig = Rig;
	}
}

FIKRetargetOpSettingsBase* FAssetRetargetLegBendOp::GetSettings()
{
	return &Settings;
}

const UScriptStruct* FAssetRetargetLegBendOp::GetSettingsType() const
{
	return FAssetRetargetLegBendSettings::StaticStruct();
}

const UScriptStruct* FAssetRetargetLegBendOp::GetType() const
{
	return StaticStruct();
}
