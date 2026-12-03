#include "Animation/Authoring/AnimationAuthoring.h"

bool FAnimationAuthoring::IsFiniteKey(const FAnimationAuthoringKey& InKey)
{
	const FVector Tangents[] = { InKey.ArriveTranslationTangent, InKey.LeaveTranslationTangent,
		InKey.ArriveScaleTangent, InKey.LeaveScaleTangent, InKey.ArriveRotationTangent, InKey.LeaveRotationTangent };
	for (const FVector& Tangent : Tangents)
	{
		if (Tangent.ContainsNaN() || Tangent.GetAbsMax() > 1000000.0)
		{
			return false;
		}
	}
	return IsFiniteTransform(InKey.LocalTransform) && (InKey.Interpolation == EAnimationAuthoringInterpolation::Step ||
		InKey.Interpolation == EAnimationAuthoringInterpolation::Linear || InKey.Interpolation == EAnimationAuthoringInterpolation::Smooth ||
		InKey.Interpolation == EAnimationAuthoringInterpolation::CubicHermite);
}

bool FAnimationAuthoring::IsFiniteTransform(const FTransform& InTransform)
{
	const FVector Translation = InTransform.GetTranslation();
	const FVector Scale = InTransform.GetScale3D();
	const FQuat Rotation = InTransform.GetRotation();
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		if (!FMath::IsFinite(Translation[Axis]) || !FMath::IsFinite(Scale[Axis]) || Scale[Axis] <= UE_SMALL_NUMBER || FMath::Abs(Translation[Axis]) > TNumericLimits<float>::Max() || Scale[Axis] > TNumericLimits<float>::Max())
		{
			return false;
		}
	}
	return !Rotation.ContainsNaN() && FMath::IsFinite(Rotation.SizeSquared()) && FMath::Abs(Rotation.SizeSquared() - 1.0) < 0.001;
}

FAnimationAuthoringClip FAnimationAuthoring::MakeReferenceClip(const TArray<FAnimationAuthoringBone>& InBones)
{
	FAnimationAuthoringClip Clip;
	Clip.Id = FGuid::NewGuid();
	Clip.Name = FName(*FString::Printf(TEXT("Motion_%s"), *Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
	Clip.Tracks.Reserve(InBones.Num());
	for (const FAnimationAuthoringBone& Bone : InBones)
	{
		FAnimationAuthoringTrack& Track = Clip.Tracks.AddDefaulted_GetRef();
		Track.Bone = Bone.Id;
		FAnimationAuthoringKey Start;
		Start.LocalTransform = Bone.LocalTransform;
		Track.Keys.Add(Start);
		FAnimationAuthoringKey End = Start;
		End.Frame = Clip.NumFrames;
		Track.Keys.Add(End);
	}
	return Clip;
}

bool FAnimationAuthoring::CompileRig(const TArray<FAnimationAuthoringBone>& InBones, FAnimationAuthoringRig& OutRig, FString& OutError)
{
	OutRig = FAnimationAuthoringRig();
	OutRig.Bones = InBones;
	TSet<FName> Names;
	for (int32 BoneIndex = 0; BoneIndex < InBones.Num(); ++BoneIndex)
	{
		const FAnimationAuthoringBone& Bone = InBones[BoneIndex];
		if (!Bone.Id.IsValid() || Bone.Name.IsNone() || OutRig.Indices.Contains(Bone.Id) || Names.Contains(Bone.Name) || !IsFiniteTransform(Bone.LocalTransform))
		{
			OutError = TEXT("Bone identity, name or reference transform is invalid.");
			return false;
		}
		if (Bone.bLimitRotation && (Bone.MinimumRotation.ContainsNaN() || Bone.MaximumRotation.ContainsNaN() || Bone.MinimumRotation.Pitch > Bone.MaximumRotation.Pitch || Bone.MinimumRotation.Yaw > Bone.MaximumRotation.Yaw || Bone.MinimumRotation.Roll > Bone.MaximumRotation.Roll))
		{
			OutError = TEXT("Bone rotation limits are invalid.");
			return false;
		}
		Names.Add(Bone.Name);
		OutRig.Indices.Add(Bone.Id, BoneIndex);
	}
	int32 RootCount = 0;
	for (const FAnimationAuthoringBone& Bone : InBones)
	{
		const int32* Parent = OutRig.Indices.Find(Bone.Parent);
		if (Bone.Parent.IsValid() && !Parent)
		{
			OutError = TEXT("A bone references a missing parent.");
			return false;
		}
		OutRig.Parents.Add(Parent ? *Parent : INDEX_NONE);
		RootCount += Parent ? 0 : 1;
	}
	if (!InBones.IsEmpty() && RootCount != 1)
	{
		OutError = TEXT("A skeletal content source must have exactly one root bone.");
		return false;
	}
	TBitArray<> Added(false, InBones.Num());
	while (OutRig.Order.Num() < InBones.Num())
	{
		const int32 PreviousCount = OutRig.Order.Num();
		for (int32 BoneIndex = 0; BoneIndex < InBones.Num(); ++BoneIndex)
		{
			const int32 Parent = OutRig.Parents[BoneIndex];
			if (!Added[BoneIndex] && (Parent == INDEX_NONE || Added[Parent]))
			{
				Added[BoneIndex] = true;
				OutRig.Order.Add(BoneIndex);
			}
		}
		if (PreviousCount == OutRig.Order.Num())
		{
			OutError = TEXT("Bone hierarchy contains a cycle.");
			return false;
		}
	}
	TArray<FTransform> ReferenceLocal;
	TArray<FTransform> ReferenceComponent;
	for (const FAnimationAuthoringBone& Bone : InBones)
	{
		ReferenceLocal.Add(Bone.LocalTransform);
	}
	UpdateComponentPose(OutRig, ReferenceLocal, ReferenceComponent);
	for (const FTransform& Transform : ReferenceComponent)
	{
		if (!IsFiniteTransform(Transform))
		{
			OutError = TEXT("Accumulated reference hierarchy exceeds the supported transform range.");
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::Validate(const TArray<FAnimationAuthoringBone>& InBones, const TArray<FAnimationAuthoringClip>& InClips, FString& OutError)
{
	FAnimationAuthoringRig Rig;
	if (!CompileRig(InBones, Rig, OutError))
	{
		return false;
	}
	TSet<FGuid> ClipIds;
	TSet<FName> ClipNames;
	for (const FAnimationAuthoringClip& Clip : InClips)
	{
		if (!Clip.Id.IsValid() || Clip.Name.IsNone() || ClipIds.Contains(Clip.Id) || ClipNames.Contains(Clip.Name) || Clip.FrameRate < 1 || Clip.FrameRate > 240 || Clip.NumFrames < 1 || Clip.NumFrames > 18000 || Clip.Contacts.Num() > 1024 || Clip.Markers.Num() > 4096 || InBones.IsEmpty())
		{
			OutError = TEXT("Clip identity, frame rate, frame count or rig is invalid.");
			return false;
		}
		ClipIds.Add(Clip.Id);
		ClipNames.Add(Clip.Name);
		TSet<FGuid> Tracks;
		for (const FAnimationAuthoringTrack& Track : Clip.Tracks)
		{
			if (!Rig.Indices.Contains(Track.Bone) || Tracks.Contains(Track.Bone))
			{
				OutError = TEXT("Clip has a duplicate track or a track for a missing bone.");
				return false;
			}
			Tracks.Add(Track.Bone);
			int32 PreviousFrame = INDEX_NONE;
			for (const FAnimationAuthoringKey& Key : Track.Keys)
			{
				if (Key.Frame < 0 || Key.Frame > Clip.NumFrames || Key.Frame <= PreviousFrame || !IsFiniteKey(Key))
				{
					OutError = TEXT("Animation keys must be finite, ordered, unique and inside the clip.");
					return false;
				}
				PreviousFrame = Key.Frame;
			}
		}
		if (Clip.Layers.Num() > 64 || (Clip.bUsePlaybackRange && (Clip.PlaybackStartFrame < 0 || Clip.PlaybackEndFrame <= Clip.PlaybackStartFrame || Clip.PlaybackEndFrame > Clip.NumFrames)))
		{
			OutError = TEXT("Layer count or playback range is invalid.");
			return false;
		}
		TSet<FGuid> LayerIds;
		TSet<FName> LayerNames;
		for (const FAnimationAuthoringLayer& Layer : Clip.Layers)
		{
			if (!Layer.Id.IsValid() || LayerIds.Contains(Layer.Id) || Layer.Name.IsNone() || LayerNames.Contains(Layer.Name) ||
				!FMath::IsFinite(Layer.Weight) || Layer.Weight < 0.0f || Layer.Weight > 1.0f ||
				(Layer.Blend != EAnimationAuthoringLayerBlend::Override && Layer.Blend != EAnimationAuthoringLayerBlend::Additive))
			{
				OutError = TEXT("Animation layer identity, blend or weight is invalid.");
				return false;
			}
			LayerIds.Add(Layer.Id);
			LayerNames.Add(Layer.Name);
			TSet<FGuid> Mask;
			for (const FGuid& Bone : Layer.BoneMask)
			{
				if (!Rig.Indices.Contains(Bone) || Mask.Contains(Bone))
				{
					OutError = TEXT("Layer bone mask contains a missing or duplicate bone.");
					return false;
				}
				Mask.Add(Bone);
			}
			FAnimationAuthoringClip LayerClip;
			LayerClip.Id = Layer.Id;
			LayerClip.Name = Layer.Name;
			LayerClip.NumFrames = Clip.NumFrames;
			LayerClip.FrameRate = Clip.FrameRate;
			LayerClip.Tracks = Layer.Tracks;
			if (!Validate(InBones, { LayerClip }, OutError))
			{
				return false;
			}
		}
		TSet<FGuid> ContactIds;
		for (const FAnimationAuthoringContact& Contact : Clip.Contacts)
		{
			if (!Contact.Id.IsValid() || ContactIds.Contains(Contact.Id) || !Rig.Indices.Contains(Contact.Bone) || (Contact.Type != EAnimationAuthoringConstraint::Position && Contact.Type != EAnimationAuthoringConstraint::LookAt) || Contact.TargetCm.ContainsNaN() || Contact.TargetCm.GetAbsMax() > TNumericLimits<float>::Max() || Contact.LocalAxis.ContainsNaN() || Contact.LocalAxis.GetAbsMax() > TNumericLimits<float>::Max() || Contact.LocalAxis.IsNearlyZero() || Contact.ChainLength < 1 || Contact.ChainLength > 32 || Contact.StartFrame < 0 || Contact.EndFrame < Contact.StartFrame || Contact.EndFrame > Clip.NumFrames || !FMath::IsFinite(Contact.Weight) || Contact.Weight < 0.0f || Contact.Weight > 1.0f)
			{
				OutError = TEXT("Animation contact constraint is invalid.");
				return false;
			}
			ContactIds.Add(Contact.Id);
		}
		TSet<FGuid> MarkerIds;
		for (const FAnimationAuthoringMarker& Marker : Clip.Markers)
		{
			if (!Marker.Id.IsValid() || MarkerIds.Contains(Marker.Id) || Marker.Name.IsNone() || Marker.Frame < 0 || Marker.Frame > Clip.NumFrames)
			{
				OutError = TEXT("Animation marker is invalid.");
				return false;
			}
			MarkerIds.Add(Marker.Id);
		}
	}
	OutError.Reset();
	return true;
}

void FAnimationAuthoring::UpdateComponentPose(const FAnimationAuthoringRig& InRig, const TArray<FTransform>& InLocal, TArray<FTransform>& OutComponent)
{
	OutComponent.SetNum(InLocal.Num());
	for (const int32 BoneIndex : InRig.Order)
	{
		const int32 Parent = InRig.Parents[BoneIndex];
		OutComponent[BoneIndex] = Parent == INDEX_NONE ? InLocal[BoneIndex] : InLocal[BoneIndex] * OutComponent[Parent];
		OutComponent[BoneIndex].NormalizeRotation();
	}
}

FTransform FAnimationAuthoring::SampleTrack(const FAnimationAuthoringTrack& InTrack, double InFrame, const FTransform& InReference)
{
	if (InTrack.Keys.IsEmpty())
	{
		return InReference;
	}
	if (InFrame <= InTrack.Keys[0].Frame)
	{
		return InTrack.Keys[0].LocalTransform;
	}
	if (InFrame >= InTrack.Keys.Last().Frame)
	{
		return InTrack.Keys.Last().LocalTransform;
	}
	int32 Low = 0;
	int32 High = InTrack.Keys.Num() - 1;
	while (High - Low > 1)
	{
		const int32 Middle = (Low + High) / 2;
		if (InTrack.Keys[Middle].Frame <= InFrame)
		{
			Low = Middle;
		}
		else
		{
			High = Middle;
		}
	}
	const FAnimationAuthoringKey& Before = InTrack.Keys[Low];
	const FAnimationAuthoringKey& After = InTrack.Keys[High];
	if (Before.Interpolation == EAnimationAuthoringInterpolation::Step)
	{
		return Before.LocalTransform;
	}
	double Alpha = (InFrame - Before.Frame) / (After.Frame - Before.Frame);
	if (Before.Interpolation == EAnimationAuthoringInterpolation::Smooth)
	{
		Alpha = Alpha * Alpha * (3.0 - 2.0 * Alpha);
	}
	if (Before.Interpolation == EAnimationAuthoringInterpolation::CubicHermite)
	{
		const double Duration = After.Frame - Before.Frame;
		const double AlphaSquared = Alpha * Alpha;
		const double AlphaCubed = AlphaSquared * Alpha;
		const auto Hermite = [Alpha, AlphaSquared, AlphaCubed, Duration](const FVector& StartValue, const FVector& LeaveTangent, const FVector& EndValue, const FVector& ArriveTangent)
		{
			return (2.0 * AlphaCubed - 3.0 * AlphaSquared + 1.0) * StartValue + (AlphaCubed - 2.0 * AlphaSquared + Alpha) * Duration * LeaveTangent +
				(-2.0 * AlphaCubed + 3.0 * AlphaSquared) * EndValue + (AlphaCubed - AlphaSquared) * Duration * ArriveTangent;
		};
		const FVector Translation = Hermite(Before.LocalTransform.GetTranslation(), Before.LeaveTranslationTangent, After.LocalTransform.GetTranslation(), After.ArriveTranslationTangent);
		FVector Scale = Hermite(Before.LocalTransform.GetScale3D(), Before.LeaveScaleTangent, After.LocalTransform.GetScale3D(), After.ArriveScaleTangent);
		// 自定义切线可能令缩放过冲；采样下限避免不可逆变换。
		Scale.X = FMath::Max(Scale.X, 0.0001);
		Scale.Y = FMath::Max(Scale.Y, 0.0001);
		Scale.Z = FMath::Max(Scale.Z, 0.0001);
		const FRotator StartRotation = Before.LocalTransform.Rotator();
		const FRotator Delta = (After.LocalTransform.Rotator() - StartRotation).GetNormalized();
		const FVector Angles = Hermite(FVector(StartRotation.Roll, StartRotation.Pitch, StartRotation.Yaw), Before.LeaveRotationTangent,
			FVector(StartRotation.Roll + Delta.Roll, StartRotation.Pitch + Delta.Pitch, StartRotation.Yaw + Delta.Yaw), After.ArriveRotationTangent);
		return FTransform(FRotator(Angles.Y, Angles.Z, Angles.X).Quaternion().GetNormalized(), Translation, Scale);
	}
	const FVector Translation = FMath::Lerp(Before.LocalTransform.GetTranslation(), After.LocalTransform.GetTranslation(), Alpha);
	const FVector Scale = FMath::Lerp(Before.LocalTransform.GetScale3D(), After.LocalTransform.GetScale3D(), Alpha);
	const FQuat Rotation = FQuat::Slerp(Before.LocalTransform.GetRotation(), After.LocalTransform.GetRotation(), Alpha).GetNormalized();
	return FTransform(Rotation, Translation, Scale);
}

void FAnimationAuthoring::LimitRotation(const FAnimationAuthoringBone& InBone, FTransform& InOutLocal)
{
	if (InBone.bLimitRotation)
	{
		FRotator Rotation = InOutLocal.GetRotation().Rotator().GetNormalized();
		Rotation.Pitch = FMath::Clamp(Rotation.Pitch, InBone.MinimumRotation.Pitch, InBone.MaximumRotation.Pitch);
		Rotation.Yaw = FMath::Clamp(Rotation.Yaw, InBone.MinimumRotation.Yaw, InBone.MaximumRotation.Yaw);
		Rotation.Roll = FMath::Clamp(Rotation.Roll, InBone.MinimumRotation.Roll, InBone.MaximumRotation.Roll);
		InOutLocal.SetRotation(Rotation.Quaternion());
	}
}

double FAnimationAuthoring::SolvePosition(const FAnimationAuthoringRig& InRig, int32 InEffector, int32 InChainLength, const FVector& InTargetCm, float InWeight, TArray<FTransform>& InOutLocal)
{
	TArray<FTransform> Component;
	UpdateComponentPose(InRig, InOutLocal, Component);
	const FVector Target = FMath::Lerp(Component[InEffector].GetLocation(), InTargetCm, static_cast<double>(InWeight));
	for (int32 Iteration = 0; Iteration < 16; ++Iteration)
	{
		if (FVector::DistSquared(Component[InEffector].GetLocation(), Target) <= 0.01)
		{
			break;
		}
		const FVector PreviousEnd = Component[InEffector].GetLocation();
		int32 Joint = InRig.Parents[InEffector];
		int32 LastJoint = Joint;
		for (int32 Link = 0; Link < InChainLength && Joint != INDEX_NONE; ++Link)
		{
			const FVector Origin = Component[Joint].GetLocation();
			const FVector CurrentDirection = Component[InEffector].GetLocation() - Origin;
			const FVector TargetDirection = Target - Origin;
			if (!CurrentDirection.IsNearlyZero() && !TargetDirection.IsNearlyZero())
			{
				const FQuat Delta = FQuat::FindBetweenNormals(CurrentDirection.GetSafeNormal(), TargetDirection.GetSafeNormal());
				FTransform Desired = Component[Joint];
				Desired.SetRotation((Delta * Desired.GetRotation()).GetNormalized());
				const int32 Parent = InRig.Parents[Joint];
				InOutLocal[Joint] = Parent == INDEX_NONE ? Desired : Desired.GetRelativeTransform(Component[Parent]);
				LimitRotation(InRig.Bones[Joint], InOutLocal[Joint]);
				UpdateComponentPose(InRig, InOutLocal, Component);
			}
			LastJoint = Joint;
			Joint = InRig.Parents[Joint];
		}
		if (LastJoint != INDEX_NONE && Component[InEffector].GetLocation().Equals(PreviousEnd, 0.000001) && FVector::DistSquared(Component[InEffector].GetLocation(), Target) > 0.01)
		{
			const FVector Direction = (Component[InEffector].GetLocation() - Component[LastJoint].GetLocation()).GetSafeNormal();
			const FVector Axis = FVector::CrossProduct(Direction, FMath::Abs(Direction.Z) < 0.9 ? FVector::UpVector : FVector::RightVector).GetSafeNormal();
			if (!Axis.IsNearlyZero() && FVector::DistSquared(Target, Component[LastJoint].GetLocation()) < FVector::DistSquared(Component[InEffector].GetLocation(), Component[LastJoint].GetLocation()))
			{
				FTransform Desired = Component[LastJoint];
				Desired.SetRotation((FQuat(Axis, 0.05) * Desired.GetRotation()).GetNormalized());
				const int32 Parent = InRig.Parents[LastJoint];
				InOutLocal[LastJoint] = Parent == INDEX_NONE ? Desired : Desired.GetRelativeTransform(Component[Parent]);
				LimitRotation(InRig.Bones[LastJoint], InOutLocal[LastJoint]);
				UpdateComponentPose(InRig, InOutLocal, Component);
			}
		}
	}
	return FVector::Distance(Component[InEffector].GetLocation(), Target);
}

bool FAnimationAuthoring::Evaluate(const FAnimationAuthoringRig& InRig, const FAnimationAuthoringClip* InClip, double InFrame, TArray<FTransform>& OutLocal, TArray<FTransform>& OutComponent, FString& OutError)
{
	if (!FMath::IsFinite(InFrame))
	{
		OutError = TEXT("Animation frame must be finite.");
		return false;
	}
	OutLocal.Reset(InRig.Bones.Num());
	for (const FAnimationAuthoringBone& Bone : InRig.Bones)
	{
		OutLocal.Add(Bone.LocalTransform);
	}
	if (InClip)
	{
		const double Frame = FMath::Clamp(InFrame, 0.0, static_cast<double>(InClip->NumFrames));
		for (const FAnimationAuthoringTrack& Track : InClip->Tracks)
		{
			const int32* BoneIndex = InRig.Indices.Find(Track.Bone);
			if (!BoneIndex)
			{
				OutError = TEXT("Animation track references a missing bone.");
				return false;
			}
			OutLocal[*BoneIndex] = SampleTrack(Track, Frame, InRig.Bones[*BoneIndex].LocalTransform);
			LimitRotation(InRig.Bones[*BoneIndex], OutLocal[*BoneIndex]);
		}
		const bool bSolo = InClip->Layers.ContainsByPredicate([](const FAnimationAuthoringLayer& Layer) { return Layer.bSolo && !Layer.bMuted; });
		for (const FAnimationAuthoringLayer& Layer : InClip->Layers)
		{
			if (Layer.bMuted || Layer.Weight <= 0.0f || (bSolo && !Layer.bSolo))
			{
				continue;
			}
			for (const FAnimationAuthoringTrack& Track : Layer.Tracks)
			{
				if (Track.Keys.IsEmpty() || (!Layer.BoneMask.IsEmpty() && !Layer.BoneMask.Contains(Track.Bone)))
				{
					continue;
				}
				const int32* Index = InRig.Indices.Find(Track.Bone);
				if (!Index)
				{
					OutError = TEXT("Animation layer references a missing bone.");
					return false;
				}
				const FTransform& Reference = InRig.Bones[*Index].LocalTransform;
				const FTransform Sample = SampleTrack(Track, Frame, Reference);
				FTransform& Result = OutLocal[*Index];
				if (Layer.Blend == EAnimationAuthoringLayerBlend::Override)
				{
					const FTransform Base = Result;
					Result.Blend(Base, Sample, Layer.Weight);
				}
				else
				{
					Result.SetTranslation(Result.GetTranslation() + (Sample.GetTranslation() - Reference.GetTranslation()) * Layer.Weight);
					const FQuat Delta = (Sample.GetRotation() * Reference.GetRotation().Inverse()).GetNormalized();
					Result.SetRotation((FQuat::Slerp(FQuat::Identity, Delta, Layer.Weight) * Result.GetRotation()).GetNormalized());
					Result.SetScale3D(Result.GetScale3D() * FMath::Lerp(FVector::OneVector, Sample.GetScale3D() / Reference.GetScale3D(), static_cast<double>(Layer.Weight)));
				}
				LimitRotation(InRig.Bones[*Index], Result);
			}
		}
		UpdateComponentPose(InRig, OutLocal, OutComponent);
		for (const FAnimationAuthoringContact& Contact : InClip->Contacts)
		{
			if (Frame < Contact.StartFrame || Frame > Contact.EndFrame || Contact.Weight <= 0.0f)
			{
				continue;
			}
			const int32* BoneIndex = InRig.Indices.Find(Contact.Bone);
			if (!BoneIndex)
			{
				OutError = TEXT("Animation contact references a missing bone.");
				return false;
			}
			if (Contact.Type == EAnimationAuthoringConstraint::Position)
			{
				SolvePosition(InRig, *BoneIndex, Contact.ChainLength, Contact.TargetCm, Contact.Weight, OutLocal);
			}
			else if (Contact.Type == EAnimationAuthoringConstraint::LookAt)
			{
				const FVector CurrentAxis = OutComponent[*BoneIndex].TransformVectorNoScale(Contact.LocalAxis).GetSafeNormal();
				const FVector TargetAxis = (Contact.TargetCm - OutComponent[*BoneIndex].GetLocation()).GetSafeNormal();
				if (!TargetAxis.IsNearlyZero())
				{
					const FQuat Delta = FQuat::Slerp(FQuat::Identity, FQuat::FindBetweenNormals(CurrentAxis, TargetAxis), Contact.Weight).GetNormalized();
					FTransform Desired = OutComponent[*BoneIndex];
					Desired.SetRotation((Delta * Desired.GetRotation()).GetNormalized());
					const int32 Parent = InRig.Parents[*BoneIndex];
					OutLocal[*BoneIndex] = Parent == INDEX_NONE ? Desired : Desired.GetRelativeTransform(OutComponent[Parent]);
					LimitRotation(InRig.Bones[*BoneIndex], OutLocal[*BoneIndex]);
				}
			}
			UpdateComponentPose(InRig, OutLocal, OutComponent);
		}
	}
	UpdateComponentPose(InRig, OutLocal, OutComponent);
	for (int32 BoneIndex = 0; BoneIndex < OutLocal.Num(); ++BoneIndex)
	{
		if (!IsFiniteTransform(OutLocal[BoneIndex]) || !IsFiniteTransform(OutComponent[BoneIndex]))
		{
			OutError = TEXT("Evaluated pose exceeds the supported transform range.");
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::Evaluate(const TArray<FAnimationAuthoringBone>& InBones, const FAnimationAuthoringClip* InClip, double InFrame, TArray<FTransform>& OutLocal, TArray<FTransform>& OutComponent, FString& OutError)
{
	FAnimationAuthoringRig Rig;
	return CompileRig(InBones, Rig, OutError) && Evaluate(Rig, InClip, InFrame, OutLocal, OutComponent, OutError);
}

bool FAnimationAuthoring::MakeComponentPose(const TArray<FAnimationAuthoringBone>& InBones, const TArray<FTransform>& InLocal, TArray<FTransform>& OutComponent, FString& OutError)
{
	FAnimationAuthoringRig Rig;
	if (InBones.Num() != InLocal.Num() || !CompileRig(InBones, Rig, OutError))
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("Pose length differs from the rig.");
		}
		return false;
	}
	for (const FTransform& Local : InLocal)
	{
		if (!IsFiniteTransform(Local))
		{
			OutError = TEXT("Pose contains an invalid local transform.");
			return false;
		}
	}
	UpdateComponentPose(Rig, InLocal, OutComponent);
	for (const FTransform& Component : OutComponent)
	{
		if (!IsFiniteTransform(Component))
		{
			OutError = TEXT("Accumulated pose exceeds the supported transform range.");
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::SolvePosition(const TArray<FAnimationAuthoringBone>& InBones, const FGuid& InEffector, int32 InChainLength, const FVector& InTargetCm, float InWeight, TArray<FTransform>& InOutLocal, FString& OutError)
{
	FAnimationAuthoringRig Rig;
	if (!CompileRig(InBones, Rig, OutError))
	{
		return false;
	}
	const int32* Effector = Rig.Indices.Find(InEffector);
	if (!Effector || InOutLocal.Num() != InBones.Num() || InChainLength < 1 || InChainLength > 32 || InTargetCm.ContainsNaN() || InTargetCm.GetAbsMax() > TNumericLimits<float>::Max() || !FMath::IsFinite(InWeight) || InWeight < 0.0f || InWeight > 1.0f)
	{
		OutError = TEXT("IK pose, chain, target or weight is invalid.");
		return false;
	}
	for (const FTransform& Local : InOutLocal)
	{
		if (!IsFiniteTransform(Local))
		{
			OutError = TEXT("IK input pose contains an invalid transform.");
			return false;
		}
	}
	TArray<FTransform> Component;
	UpdateComponentPose(Rig, InOutLocal, Component);
	for (const FTransform& Transform : Component)
	{
		if (!IsFiniteTransform(Transform))
		{
			OutError = TEXT("IK input hierarchy exceeds the supported transform range.");
			return false;
		}
	}
	TArray<FTransform> Candidate = InOutLocal;
	SolvePosition(Rig, *Effector, InChainLength, InTargetCm, InWeight, Candidate);
	UpdateComponentPose(Rig, Candidate, Component);
	for (int32 BoneIndex = 0; BoneIndex < Candidate.Num(); ++BoneIndex)
	{
		if (!IsFiniteTransform(Candidate[BoneIndex]) || !IsFiniteTransform(Component[BoneIndex]))
		{
			OutError = TEXT("IK result exceeds the supported transform range.");
			return false;
		}
	}
	InOutLocal = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::SetKey(FAnimationAuthoringClip& InOutClip, const FGuid& InBone, const FAnimationAuthoringKey& InKey, FString& OutError)
{
	if (InOutClip.bLocked || !InBone.IsValid() || InKey.Frame < 0 || InKey.Frame > InOutClip.NumFrames || !IsFiniteKey(InKey))
	{
		OutError = TEXT("Cannot set this key on the clip.");
		return false;
	}
	FAnimationAuthoringTrack* Track = InOutClip.Tracks.FindByPredicate([&InBone](const FAnimationAuthoringTrack& Entry) { return Entry.Bone == InBone; });
	if (!Track)
	{
		Track = &InOutClip.Tracks.AddDefaulted_GetRef();
		Track->Bone = InBone;
	}
	FAnimationAuthoringKey* Existing = Track->Keys.FindByPredicate([&InKey](const FAnimationAuthoringKey& Key) { return Key.Frame == InKey.Frame; });
	if (Existing)
	{
		*Existing = InKey;
	}
	else
	{
		Track->Keys.Add(InKey);
		Track->Keys.Sort([](const FAnimationAuthoringKey& First, const FAnimationAuthoringKey& Second) { return First.Frame < Second.Frame; });
	}
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::RemoveKey(FAnimationAuthoringClip& InOutClip, const FGuid& InBone, int32 InFrame, FString& OutError)
{
	FAnimationAuthoringTrack* Track = InOutClip.Tracks.FindByPredicate([&InBone](const FAnimationAuthoringTrack& Entry) { return Entry.Bone == InBone; });
	if (InOutClip.bLocked || !Track)
	{
		OutError = TEXT("Cannot remove a key from a locked clip or missing track.");
		return false;
	}
	if (Track->Keys.RemoveAll([InFrame](const FAnimationAuthoringKey& Key) { return Key.Frame == InFrame; }) == 0)
	{
		OutError = TEXT("The selected key does not exist.");
		return false;
	}
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::MoveKeys(FAnimationAuthoringClip& InOutClip, const FGuid& InBone, int32 InFirstFrame, int32 InLastFrame, int32 InOffset, bool bInCopy, FString& OutError, const FGuid& InLayer)
{
	TArray<FAnimationAuthoringTrack>* Tracks = &InOutClip.Tracks;
	if (InLayer.IsValid())
	{
		FAnimationAuthoringLayer* Layer = InOutClip.Layers.FindByPredicate([&InLayer](const FAnimationAuthoringLayer& Entry) { return Entry.Id == InLayer; });
		if (!Layer || Layer->bLocked)
		{
			OutError = TEXT("Missing or locked animation layer.");
			return false;
		}
		Tracks = &Layer->Tracks;
	}
	FAnimationAuthoringTrack* Track = Tracks->FindByPredicate([&InBone](const FAnimationAuthoringTrack& Entry) { return Entry.Bone == InBone; });
	if (InOutClip.bLocked || !Track || InFirstFrame < 0 || InLastFrame < InFirstFrame || InLastFrame > InOutClip.NumFrames)
	{
		OutError = TEXT("Invalid key range or locked clip.");
		return false;
	}
	TArray<FAnimationAuthoringKey> Result;
	TArray<FAnimationAuthoringKey> Moved;
	for (const FAnimationAuthoringKey& Key : Track->Keys)
	{
		if (Key.Frame >= InFirstFrame && Key.Frame <= InLastFrame)
		{
			const int64 Destination = static_cast<int64>(Key.Frame) + InOffset;
			if (Destination < 0 || Destination > InOutClip.NumFrames)
			{
				OutError = TEXT("Moved key would leave the clip range.");
				return false;
			}
			FAnimationAuthoringKey Copy = Key;
			Copy.Frame = static_cast<int32>(Destination);
			Moved.Add(Copy);
			if (bInCopy)
			{
				Result.Add(Key);
			}
		}
		else
		{
			Result.Add(Key);
		}
	}
	for (const FAnimationAuthoringKey& Key : Moved)
	{
		if (Result.ContainsByPredicate([&Key](const FAnimationAuthoringKey& Existing) { return Existing.Frame == Key.Frame; }))
		{
			OutError = TEXT("Moved keys would overwrite another key; select an explicit replacement instead.");
			return false;
		}
		Result.Add(Key);
	}
	Result.Sort([](const FAnimationAuthoringKey& First, const FAnimationAuthoringKey& Second) { return First.Frame < Second.Frame; });
	Track->Keys = MoveTemp(Result);
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::Retime(FAnimationAuthoringClip& InOutClip, int32 InNumFrames, FString& OutError)
{
	if (InOutClip.bLocked || InOutClip.NumFrames < 1 || InNumFrames < 1 || InNumFrames > 18000)
	{
		OutError = TEXT("Invalid retime length or locked clip.");
		return false;
	}
	FAnimationAuthoringClip Candidate = InOutClip;
	const double Scale = static_cast<double>(InNumFrames) / InOutClip.NumFrames;
	TArray<FAnimationAuthoringTrack*> Tracks;
	for (FAnimationAuthoringTrack& Track : Candidate.Tracks)
	{
		Tracks.Add(&Track);
	}
	for (FAnimationAuthoringLayer& Layer : Candidate.Layers)
	{
		if (Layer.bLocked)
		{
			OutError = TEXT("Retiming cannot modify a locked layer.");
			return false;
		}
		for (FAnimationAuthoringTrack& Track : Layer.Tracks)
		{
			Tracks.Add(&Track);
		}
	}
	for (FAnimationAuthoringTrack* TrackPointer : Tracks)
	{
		FAnimationAuthoringTrack& Track = *TrackPointer;
		int32 PreviousFrame = INDEX_NONE;
		for (FAnimationAuthoringKey& Key : Track.Keys)
		{
			Key.Frame = FMath::RoundToInt(Key.Frame * Scale);
			Key.ArriveTranslationTangent /= Scale;
			Key.LeaveTranslationTangent /= Scale;
			Key.ArriveScaleTangent /= Scale;
			Key.LeaveScaleTangent /= Scale;
			Key.ArriveRotationTangent /= Scale;
			Key.LeaveRotationTangent /= Scale;
			if (Key.Frame <= PreviousFrame || !IsFiniteKey(Key))
			{
				OutError = TEXT("Retiming collapses distinct keys or exceeds the supported tangent range.");
				return false;
			}
			PreviousFrame = Key.Frame;
		}
	}
	for (FAnimationAuthoringContact& Contact : Candidate.Contacts)
	{
		Contact.StartFrame = FMath::RoundToInt(Contact.StartFrame * Scale);
		Contact.EndFrame = FMath::RoundToInt(Contact.EndFrame * Scale);
	}
	for (FAnimationAuthoringMarker& Marker : Candidate.Markers)
	{
		Marker.Frame = FMath::RoundToInt(Marker.Frame * Scale);
	}
	Candidate.PlaybackStartFrame = FMath::RoundToInt(Candidate.PlaybackStartFrame * Scale);
	Candidate.PlaybackEndFrame = FMath::RoundToInt(Candidate.PlaybackEndFrame * Scale);
	if (Candidate.bUsePlaybackRange && Candidate.PlaybackStartFrame >= Candidate.PlaybackEndFrame)
	{
		OutError = TEXT("Retiming collapses the playback range.");
		return false;
	}
	Candidate.NumFrames = InNumFrames;
	InOutClip = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::MirrorPose(const FAnimationAuthoringRig& InRig, const TMap<FGuid, FGuid>& InPairs, const TArray<FTransform>& InLocal, TArray<FTransform>& OutLocal, FString& OutError)
{
	if (InLocal.Num() != InRig.Bones.Num())
	{
		OutError = TEXT("Cannot mirror a pose of a different rig.");
		return false;
	}
	for (const TPair<FGuid, FGuid>& Pair : InPairs)
	{
		const FGuid* Reverse = InPairs.Find(Pair.Value);
		if (!InRig.Indices.Contains(Pair.Key) || !InRig.Indices.Contains(Pair.Value) || !Reverse || *Reverse != Pair.Key)
		{
			OutError = TEXT("Mirror pairs must be valid reciprocal bone mappings.");
			return false;
		}
	}
	TArray<FTransform> Component;
	TArray<FTransform> ReferenceLocal;
	TArray<FTransform> ReferenceComponent;
	for (int32 BoneIndex = 0; BoneIndex < InLocal.Num(); ++BoneIndex)
	{
		if (!IsFiniteTransform(InLocal[BoneIndex]))
		{
			OutError = TEXT("Mirror pose contains an invalid transform.");
			return false;
		}
		ReferenceLocal.Add(InRig.Bones[BoneIndex].LocalTransform);
	}
	UpdateComponentPose(InRig, InLocal, Component);
	UpdateComponentPose(InRig, ReferenceLocal, ReferenceComponent);
	for (const FTransform& Transform : Component)
	{
		if (!IsFiniteTransform(Transform))
		{
			OutError = TEXT("Mirror input hierarchy exceeds the supported transform range.");
			return false;
		}
	}
	TArray<FTransform> Mirrored = Component;
	for (int32 BoneIndex = 0; BoneIndex < InRig.Bones.Num(); ++BoneIndex)
	{
		int32 SourceIndex = BoneIndex;
		if (const FGuid* Pair = InPairs.Find(InRig.Bones[BoneIndex].Id))
		{
			const int32* Index = InRig.Indices.Find(*Pair);
			if (!Index)
			{
				OutError = TEXT("Mirror pair references a missing bone.");
				return false;
			}
			SourceIndex = *Index;
		}
		FTransform Delta = ReferenceComponent[SourceIndex].Inverse() * Component[SourceIndex];
		Delta.Mirror(EAxis::Y, EAxis::Y);
		Mirrored[BoneIndex] = ReferenceComponent[BoneIndex] * Delta;
		Mirrored[BoneIndex].NormalizeRotation();
	}
	TArray<FTransform> Candidate;
	Candidate.SetNum(InLocal.Num());
	for (const int32 BoneIndex : InRig.Order)
	{
		const int32 Parent = InRig.Parents[BoneIndex];
		Candidate[BoneIndex] = Parent == INDEX_NONE ? Mirrored[BoneIndex] : Mirrored[BoneIndex].GetRelativeTransform(Mirrored[Parent]);
		LimitRotation(InRig.Bones[BoneIndex], Candidate[BoneIndex]);
	}
	UpdateComponentPose(InRig, Candidate, Component);
	for (int32 BoneIndex = 0; BoneIndex < Candidate.Num(); ++BoneIndex)
	{
		if (!IsFiniteTransform(Candidate[BoneIndex]) || !IsFiniteTransform(Component[BoneIndex]))
		{
			OutError = TEXT("Mirrored pose exceeds the supported transform range.");
			return false;
		}
	}
	OutLocal = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

bool FAnimationAuthoring::SetLayerKey(FAnimationAuthoringClip& InOutClip, const FGuid& InLayer, const FGuid& InBone, const FAnimationAuthoringKey& InKey, FString& OutError)
{
	FAnimationAuthoringLayer* Layer = InOutClip.Layers.FindByPredicate([&InLayer](const FAnimationAuthoringLayer& Entry) { return Entry.Id == InLayer; });
	if (InOutClip.bLocked || !Layer || Layer->bLocked)
	{
		OutError = TEXT("The selected animation layer is missing or locked.");
		return false;
	}
	FAnimationAuthoringClip Temporary;
	Temporary.NumFrames = InOutClip.NumFrames;
	Temporary.Tracks = Layer->Tracks;
	if (!SetKey(Temporary, InBone, InKey, OutError))
	{
		return false;
	}
	Layer->Tracks = MoveTemp(Temporary.Tracks);
	return true;
}

bool FAnimationAuthoring::RemoveLayerKey(FAnimationAuthoringClip& InOutClip, const FGuid& InLayer, const FGuid& InBone, int32 InFrame, FString& OutError)
{
	FAnimationAuthoringLayer* Layer = InOutClip.Layers.FindByPredicate([&InLayer](const FAnimationAuthoringLayer& Entry) { return Entry.Id == InLayer; });
	if (InOutClip.bLocked || !Layer || Layer->bLocked)
	{
		OutError = TEXT("The selected animation layer is missing or locked.");
		return false;
	}
	FAnimationAuthoringClip Temporary;
	Temporary.NumFrames = InOutClip.NumFrames;
	Temporary.Tracks = Layer->Tracks;
	if (!RemoveKey(Temporary, InBone, InFrame, OutError))
	{
		return false;
	}
	Layer->Tracks = MoveTemp(Temporary.Tracks);
	return true;
}

bool FAnimationAuthoring::MoveLayerKeys(FAnimationAuthoringClip& InOutClip, const FGuid& InLayer, const FGuid& InBone, int32 InFirstFrame, int32 InLastFrame, int32 InOffset, bool bInCopy, FString& OutError)
{
	FAnimationAuthoringLayer* Layer = InOutClip.Layers.FindByPredicate([&InLayer](const FAnimationAuthoringLayer& Entry) { return Entry.Id == InLayer; });
	if (InOutClip.bLocked || !Layer || Layer->bLocked)
	{
		OutError = TEXT("The selected animation layer is missing or locked.");
		return false;
	}
	FAnimationAuthoringClip Temporary;
	Temporary.NumFrames = InOutClip.NumFrames;
	Temporary.Tracks = Layer->Tracks;
	if (!MoveKeys(Temporary, InBone, InFirstFrame, InLastFrame, InOffset, bInCopy, OutError))
	{
		return false;
	}
	Layer->Tracks = MoveTemp(Temporary.Tracks);
	return true;
}

bool FAnimationAuthoring::SetPlaybackRange(FAnimationAuthoringClip& InOutClip, bool bInEnabled, int32 InStartFrame, int32 InEndFrame, FString& OutError)
{
	if (InOutClip.bLocked || InOutClip.NumFrames < 1 || (bInEnabled && (InStartFrame < 0 || InEndFrame <= InStartFrame || InEndFrame > InOutClip.NumFrames)))
	{
		OutError = TEXT("Playback range must be a nonempty interval within an unlocked clip.");
		return false;
	}
	InOutClip.bUsePlaybackRange = bInEnabled;
	InOutClip.PlaybackStartFrame = bInEnabled ? InStartFrame : 0;
	InOutClip.PlaybackEndFrame = bInEnabled ? InEndFrame : InOutClip.NumFrames;
	OutError.Reset();
	return true;
}

double FAnimationAuthoring::MapPlaybackFrame(const FAnimationAuthoringClip& InClip, double InFrame)
{
	const double Start = InClip.bUsePlaybackRange ? InClip.PlaybackStartFrame : 0;
	const double End = InClip.bUsePlaybackRange ? InClip.PlaybackEndFrame : InClip.NumFrames;
	if (!FMath::IsFinite(InFrame) || End <= Start)
	{
		return Start;
	}
	if (!InClip.bLoop)
	{
		return FMath::Clamp(InFrame, Start, End);
	}
	const double Length = End - Start;
	double Offset = FMath::Fmod(InFrame - Start, Length);
	if (Offset < 0.0)
	{
		Offset += Length;
	}
	return Start + Offset;
}

double FAnimationAuthoring::AdvancePlayback(const FAnimationAuthoringClip& InClip, double InFrame, float InDeltaSeconds,
	float InPlaybackRate, bool& bInOutPlaying)
{
	const double End = InClip.bUsePlaybackRange ? InClip.PlaybackEndFrame : InClip.NumFrames;
	const double Requested = InFrame + static_cast<double>(InDeltaSeconds) * InClip.FrameRate * InPlaybackRate;
	if (!InClip.bLoop && Requested >= End) bInOutPlaying = false;
	return MapPlaybackFrame(InClip, Requested);
}

double FAnimationAuthoring::GetPlaybackStartFrame(const FAnimationAuthoringClip& InClip, double InCurrentFrame)
{
	const double Start = InClip.bUsePlaybackRange ? InClip.PlaybackStartFrame : 0;
	const double End = InClip.bUsePlaybackRange ? InClip.PlaybackEndFrame : InClip.NumFrames;
	return InCurrentFrame < Start || InCurrentFrame >= End ? Start : InCurrentFrame;
}
