#pragma once

#include "AnimationRuntime.h"
#include "Engine/SkeletalMesh.h"
#include "RetargetEditor/IKRetargeterController.h"
#include "Retargeter/RetargetOps/AlignPoleVectorOp.h"
#include "Retargeter/RetargetOps/OffsetGoalsOp.h"
#include "Retargeter/RetargetOps/PinBoneOp.h"
#include "Retargeter/RetargetOps/RunIKRigOp.h"
#include "Rig/Solvers/IKRigLimbSolver.h"
#include "RigEditor/IKRigController.h"

namespace CharacterRetargetCalibration
{
	// 人形校准的距离以头骨离根骨的高度为单位。旋转是对齐后的角度增量。
	inline constexpr double ShoulderForward = 0.013642565;
	inline constexpr double ClavicleBackward = 0.020463847;
	inline constexpr double HeadBackward = 0.020463847;
	inline constexpr double NeckBackward = 0.034106412;
	inline constexpr double AnkleInward = 0.000020463847;
	inline constexpr double KneeInwardDegrees = 7.95;
	inline constexpr double HeadUpDegrees = 24.0;

	struct FHumanoid
	{
		const FBoneChain* Arms[2] = {};
		const FBoneChain* Legs[2] = {};
		FName Clavicles[2];
		FName Head;
		FName Neck;
		FVector Side;
		FVector Forward;
		double Height = 0.0;
	};

	inline bool Resolve(const UIKRetargeterController& Controller, const USkeletalMesh& Mesh, FHumanoid& Out)
	{
		const UIKRigController* Target = UIKRigController::GetController(Controller.GetIKRig(ERetargetSourceOrTarget::Target));
		const UIKRigController* Source = UIKRigController::GetController(Controller.GetIKRig(ERetargetSourceOrTarget::Source));
		const FIKRetargetRunIKRigOp* LegIK = Controller.GetFirstRetargetOpOfType<FIKRetargetRunIKRigOp>();
		if (!Source || !Target || !LegIK || !LegIK->IsEnabled()) return false;

		const FBoneChain* Head = Target->GetRetargetChainByName(TEXT("Head"));
		const FBoneChain* Neck = Target->GetRetargetChainByName(TEXT("Neck"));
		if (!Head || !Neck || !Source->GetRetargetChainByName(TEXT("Head")) || !Source->GetRetargetChainByName(TEXT("Neck"))) return false;

		const FReferenceSkeleton& Skeleton = Mesh.GetRefSkeleton();
		const int32 HeadIndex = Skeleton.FindBoneIndex(Head->EndBone.BoneName);
		const int32 NeckIndex = Skeleton.FindBoneIndex(Neck->EndBone.BoneName);
		if (HeadIndex <= 0 || NeckIndex <= 0 || !Skeleton.BoneIsChildOf(HeadIndex, NeckIndex)) return false;
		Out.Head = Head->EndBone.BoneName;
		Out.Neck = Neck->EndBone.BoneName;

		TArray<FTransform> Reference;
		FAnimationRuntime::FillUpComponentSpaceTransforms(Skeleton, Skeleton.GetRefBonePose(), Reference);
		int32 ShoulderIndices[2];
		const FName ArmNames[] = {TEXT("LeftArm"), TEXT("RightArm")};
		const FName LegNames[] = {TEXT("LeftLeg"), TEXT("RightLeg")};
		const FName ClavicleNames[] = {TEXT("LeftClavicle"), TEXT("RightClavicle")};
		for (int32 Index = 0; Index < 2; ++Index)
		{
			Out.Arms[Index] = Target->GetRetargetChainByName(ArmNames[Index]);
			Out.Legs[Index] = Target->GetRetargetChainByName(LegNames[Index]);
			const FBoneChain* Clavicle = Target->GetRetargetChainByName(ClavicleNames[Index]);
			if (!Out.Arms[Index] || !Out.Legs[Index] || !Clavicle || !Source->GetRetargetChainByName(ArmNames[Index]) ||
				!LegIK->Settings.Chains.ContainsByPredicate([Name = LegNames[Index]](const FIKRetargetRunIKRigChainSettings& Settings)
				{
					return Settings.TargetChainName == Name && Settings.bEnableIK;
				}))
			{
				return false;
			}

			const int32 Shoulder = Skeleton.FindBoneIndex(Out.Arms[Index]->StartBone.BoneName);
			const int32 Wrist = Skeleton.FindBoneIndex(Out.Arms[Index]->EndBone.BoneName);
			const int32 ClavicleIndex = Skeleton.FindBoneIndex(Clavicle->EndBone.BoneName);
			if (Shoulder <= 0 || Wrist <= 0 || ClavicleIndex <= 0 || Skeleton.GetParentIndex(Shoulder) != ClavicleIndex ||
				Skeleton.GetParentIndex(Wrist) <= 0 || Skeleton.GetParentIndex(Skeleton.GetParentIndex(Wrist)) != Shoulder)
			{
				return false;
			}
			ShoulderIndices[Index] = Shoulder;
			Out.Clavicles[Index] = Clavicle->EndBone.BoneName;
		}

		const FVector Span = Reference[ShoulderIndices[0]].GetLocation() - Reference[ShoulderIndices[1]].GetLocation();
		Out.Side = FVector::VectorPlaneProject(Span, FVector::UpVector).GetSafeNormal();
		Out.Forward = FVector::CrossProduct(FVector::UpVector, Out.Side);
		Out.Height = Reference[HeadIndex].GetLocation().Z - Reference[0].GetLocation().Z;
		return !Out.Side.IsNearlyZero() && Out.Height > UE_SMALL_NUMBER;
	}

	template<class T>
	T* AddOp(UIKRetargeterController& Controller, FName Parent = NAME_None)
	{
		const int32 Index = Controller.AddRetargetOp(T::StaticStruct(), Parent);
		return Index == INDEX_NONE ? nullptr : static_cast<T*>(Controller.GetRetargetOpByIndex(Index));
	}

	inline bool AddPinOp(UIKRetargeterController& Controller, FName Name, TConstArrayView<FName> Bones,
		const FTransform& Offset, bool bTranslate, bool bRotate, bool bPropagate)
	{
		const int32 Index = Controller.AddRetargetOp(FIKRetargetPinBoneOp::StaticStruct());
		if (Index == INDEX_NONE) return false;

		FIKRetargetPinBoneOpSettings& Settings = static_cast<FIKRetargetPinBoneOp*>(Controller.GetRetargetOpByIndex(Index))->Settings;
		Settings.SkeletonToCopyFrom = ERetargetSourceOrTarget::Target;
		Settings.bCopyTranslation = bTranslate;
		Settings.bCopyRotation = bRotate;
		Settings.bCopyScale = false;
		Settings.bPropagateToChildren = bPropagate;
		Settings.GlobalOffset = Offset;
		for (const FName Bone : Bones)
		{
			FPinBoneData& Pair = Settings.BonesToPin.AddDefaulted_GetRef();
			Pair.BoneToCopyFrom.BoneName = Bone;
			Pair.BoneToCopyTo.BoneName = Bone;
		}
		Controller.SetOpName(Name, Index);
		return true;
	}

	inline bool Configure(UIKRetargeterController& Controller, UIKRigDefinition& DefaultRig, UIKRigDefinition& WristRig,
		USkeletalMesh& Mesh, const FHumanoid& Rig)
	{
		UIKRigController* WristController = UIKRigController::GetController(&WristRig);
		if (!WristController || !WristController->SetSkeletalMesh(&Mesh)) return false;
		const FName LegSolver = Controller.GetFirstRetargetOpOfType<FIKRetargetRunIKRigOp>()->GetName();
		FIKRetargetOffsetGoalsOp* Ankles = AddOp<FIKRetargetOffsetGoalsOp>(Controller, LegSolver);
		if (!Ankles) return false;
		for (int32 Index = 0; Index < 2; ++Index)
		{
			FIKRetargetOffsetGoalsChainSettings& Offset = Ankles->Settings.Chains.Emplace_GetRef(Rig.Legs[Index]->ChainName);
			Offset.Alpha = 1.0;
			Offset.GlobalTranslationOffset = Rig.Side * ((Index == 0 ? -1.0 : 1.0) * AnkleInward * Rig.Height);
		}

		FIKRetargetAlignPoleVectorOp* Knees = AddOp<FIKRetargetAlignPoleVectorOp>(Controller);
		if (!Knees) return false;
		for (int32 Index = 0; Index < 2; ++Index)
		{
			FRetargetPoleVectorSettings& Pole = Knees->Settings.ChainsToAlign.Emplace_GetRef(Rig.Legs[Index]->ChainName);
			Pole.bEnabled = true;
			Pole.AlignAlpha = 0.0;
			Pole.StaticAngularOffset = (Index == 0 ? -1.0 : 1.0) * KneeInwardDegrees;
		}

		const FName Shoulders[] = {Rig.Clavicles[0], Rig.Arms[0]->StartBone.BoneName, Rig.Clavicles[1], Rig.Arms[1]->StartBone.BoneName};
		if (!AddPinOp(Controller, TEXT("Shoulder Alignment"), Shoulders,
			FTransform(Rig.Forward * (ShoulderForward * Rig.Height)), true, false, false)) return false;

		for (const FBoneChain* Arm : Rig.Arms)
		{
			const FName Goal = WristController->AddNewGoal(Arm->EndBone.BoneName, Arm->EndBone.BoneName);
			const int32 Solver = WristController->AddSolver(FIKRigLimbSolver::StaticStruct());
			if (Goal.IsNone() || Solver == INDEX_NONE || !WristController->SetStartBone(Arm->StartBone.BoneName, Solver) ||
				!WristController->ConnectGoalToSolver(Goal, Solver)) return false;

			UIKRigLimbSolverController* Limb = Cast<UIKRigLimbSolverController>(WristController->GetSolverController(Solver));
			if (!Limb) return false;
			FIKRigLimbSolverSettings Settings = Limb->GetSolverSettings();
			// 手腕目标直接取输入姿态。即使腕部已在目标，肘部也需随肩重新解算。
			Settings.bEnableLimit = true;
			Settings.bEnableTwistCorrection = false;
			Limb->SetSolverSettings(Settings);
		}

		constexpr ERetargetSourceOrTarget Target = ERetargetSourceOrTarget::Target;
		// 添加时由 UE 初始化独立的手部 IK 阶段；恢复默认 Rig 不会重绑现有操作。
		Controller.SetIKRig(Target, &WristRig);
		const int32 WristIK = Controller.AddRetargetOp(FIKRetargetRunIKRigOp::StaticStruct());
		Controller.SetIKRig(Target, &DefaultRig);
		if (WristIK == INDEX_NONE) return false;
		Controller.SetOpName(TEXT("Preserve Wrist Positions"), WristIK);

		const FName Head[] = {Rig.Head};
		const FName Neck[] = {Rig.Neck};
		return AddPinOp(Controller, TEXT("Head Look Forward"), Head,
				FTransform(FQuat(Rig.Side, FMath::DegreesToRadians(HeadUpDegrees))), false, true, true) &&
			AddPinOp(Controller, TEXT("Head Position"), Head,
				FTransform(-Rig.Forward * (HeadBackward * Rig.Height)), true, false, true) &&
			AddPinOp(Controller, TEXT("Neck Alignment"), Neck,
				FTransform(-Rig.Forward * (NeckBackward * Rig.Height)), true, false, false) &&
			AddPinOp(Controller, TEXT("Clavicle Alignment"), Rig.Clavicles,
				FTransform(-Rig.Forward * (ClavicleBackward * Rig.Height)), true, false, false);
	}
}
