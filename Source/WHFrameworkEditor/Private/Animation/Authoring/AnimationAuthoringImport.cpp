#include "Animation/Authoring/AnimationAuthoringImport.h"

#include "Animation/Authoring/AnimationAuthoring.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "ReferenceSkeleton.h"

bool FAnimationAuthoringImport::ImportSkeleton(const USkeleton& InSkeleton, TArray<FAnimationAuthoringBone>& OutBones, FString& OutError)
{
	if (!IsInGameThread())
	{
		OutError = TEXT("Skeleton import must run on the editor game thread.");
		return false;
	}
	const FReferenceSkeleton& Reference = InSkeleton.GetReferenceSkeleton();
	if (Reference.GetRawBoneNum() < 1 || Reference.GetRawBoneNum() > 256)
	{
		OutError = TEXT("Imported skeleton must contain between one and 256 raw bones.");
		return false;
	}
	TArray<FAnimationAuthoringBone> Candidate;
	Candidate.Reserve(Reference.GetRawBoneNum());
	for (int32 Index = 0; Index < Reference.GetRawBoneNum(); ++Index)
	{
		FAnimationAuthoringBone& Bone = Candidate.AddDefaulted_GetRef();
		Bone.Name = Reference.GetBoneName(Index);
		const FAnimationAuthoringBone* Existing = OutBones.FindByPredicate([&Bone](const FAnimationAuthoringBone& Entry) { return Entry.Name == Bone.Name; });
		if (Existing)
		{
			Bone = *Existing;
		}
		else
		{
			Bone.Id = FGuid::NewGuid();
		}
		Bone.LocalTransform = Reference.GetRefBonePose()[Index];
		const int32 Parent = Reference.GetParentIndex(Index);
		if (Parent >= Index || Parent < INDEX_NONE)
		{
			OutError = TEXT("Skeleton raw hierarchy is not parent-first.");
			return false;
		}
		Bone.Parent = Parent == INDEX_NONE ? FGuid() : Candidate[Parent].Id;
	}
	FAnimationAuthoringRig Rig;
	if (!FAnimationAuthoring::CompileRig(Candidate, Rig, OutError))
	{
		return false;
	}
	OutBones = MoveTemp(Candidate);
	return true;
}

bool FAnimationAuthoringImport::ImportSequence(const UAnimSequence& InSequence, const TArray<FAnimationAuthoringBone>& InBones, FAnimationAuthoringClip& OutClip, FString& OutError)
{
	if (!IsInGameThread())
	{
		OutError = TEXT("Animation import must run on the editor game thread.");
		return false;
	}
	FAnimationAuthoringRig Rig;
	if (!FAnimationAuthoring::CompileRig(InBones, Rig, OutError) || InBones.IsEmpty())
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("Import the target skeleton before importing an animation.");
		}
		return false;
	}
	const USkeleton* Skeleton = InSequence.GetSkeleton();
	IAnimationDataModel* Model = const_cast<UAnimSequence&>(InSequence).GetDataModel();
	if (!Skeleton || !Model || InSequence.AdditiveAnimType != AAT_None || !FMath::IsNearlyEqual(InSequence.RateScale, 1.0f) || (InSequence.Interpolation != EAnimInterpolationType::Step && InSequence.Interpolation != EAnimInterpolationType::Linear))
	{
		OutError = TEXT("Import requires a non-additive sequence with editable source data and RateScale=1.");
		return false;
	}
	const FReferenceSkeleton& Reference = Skeleton->GetReferenceSkeleton();
	if (Reference.GetRawBoneNum() != InBones.Num())
	{
		OutError = TEXT("Animation skeleton bone count differs; this operation does not retarget.");
		return false;
	}
	TMap<FName, FGuid> BoneIds;
	for (const FAnimationAuthoringBone& Bone : InBones)
	{
		const int32 Index = Reference.FindBoneIndex(Bone.Name);
		const int32* Parent = Rig.Indices.Find(Bone.Parent);
		const FName ExpectedParent = Parent ? InBones[*Parent].Name : NAME_None;
		const int32 ParentIndex = Index == INDEX_NONE ? INDEX_NONE : Reference.GetParentIndex(Index);
		const FName ActualParent = ParentIndex == INDEX_NONE ? NAME_None : Reference.GetBoneName(ParentIndex);
		if (Index == INDEX_NONE || ExpectedParent != ActualParent || !Reference.GetRefBonePose()[Index].Equals(Bone.LocalTransform, 0.001))
		{
			OutError = TEXT("Animation reference skeleton is incompatible: ") + Bone.Name.ToString();
			return false;
		}
		BoneIds.Add(Bone.Name, Bone.Id);
	}
	if (Model->GetNumberOfFloatCurves() != 0 || Model->GetNumberOfTransformCurves() != 0 || Model->GetNumberOfAttributes() != 0 || !InSequence.AuthoredSyncMarkers.IsEmpty())
	{
		OutError = TEXT("Sequence contains curves, attributes or sync markers outside this source format. Import a prepared bone-only copy; no data has been discarded.");
		return false;
	}
	for (const FAnimNotifyEvent& Notify : InSequence.Notifies)
	{
		if (Notify.Notify || Notify.NotifyStateClass || Notify.NotifyName.IsNone() || Notify.GetDuration() > 0.0f)
		{
			OutError = TEXT("Only instantaneous named cosmetic notifies can be imported without loss.");
			return false;
		}
	}
	const FFrameRate Rate = Model->GetFrameRate();
	const double ExactRate = Rate.AsDecimal();
	if (!FMath::IsFinite(ExactRate) || ExactRate < 1.0 || ExactRate > 240.0)
	{
		OutError = TEXT("Imported frame rate is outside the supported range.");
		return false;
	}
	const int32 FramesPerSecond = FMath::RoundToInt(ExactRate);
	if (!FMath::IsNearlyEqual(ExactRate, static_cast<double>(FramesPerSecond), 0.000001) || FramesPerSecond < 1 || FramesPerSecond > 240 || Model->GetNumberOfFrames() < 1 || Model->GetNumberOfFrames() > 18000 || static_cast<int64>(Model->GetNumberOfKeys()) * InBones.Num() > 4000000)
	{
		OutError = TEXT("Imported frame rate, duration or sample budget is unsupported; resample an explicit copy first.");
		return false;
	}
	FAnimationAuthoringClip Candidate;
	Candidate.Id = OutClip.Id.IsValid() ? OutClip.Id : FGuid::NewGuid();
	Candidate.Name = OutClip.Name.IsNone() ? InSequence.GetFName() : OutClip.Name;
	Candidate.FrameRate = FramesPerSecond;
	Candidate.NumFrames = Model->GetNumberOfFrames();
	Candidate.bLoop = InSequence.bLoop;
	Candidate.bRootMotion = InSequence.bEnableRootMotion;
	TArray<FName> Names;
	Model->GetBoneTrackNames(Names);
	for (const FName Name : Names)
	{
		const FGuid* Bone = BoneIds.Find(Name);
		if (!Bone)
		{
			OutError = TEXT("Animation has a track for a bone outside the source rig: ") + Name.ToString();
			return false;
		}
		TArray<FTransform> Transforms;
		Model->GetBoneTrackTransforms(Name, Transforms);
		if (Transforms.Num() != Candidate.NumFrames + 1)
		{
			OutError = TEXT("Animation track sample count is inconsistent.");
			return false;
		}
		FAnimationAuthoringTrack& Track = Candidate.Tracks.AddDefaulted_GetRef();
		Track.Bone = *Bone;
		for (int32 Frame = 0; Frame < Transforms.Num(); ++Frame)
		{
			FAnimationAuthoringKey& Key = Track.Keys.AddDefaulted_GetRef();
			Key.Frame = Frame;
			Key.LocalTransform = Transforms[Frame];
			Key.LocalTransform.NormalizeRotation();
			Key.Interpolation = InSequence.Interpolation == EAnimInterpolationType::Step ? EAnimationAuthoringInterpolation::Step : EAnimationAuthoringInterpolation::Linear;
		}
	}
	for (const FAnimNotifyEvent& Notify : InSequence.Notifies)
	{
		const double ExactFrame = static_cast<double>(Notify.GetTime()) * FramesPerSecond;
		if (!FMath::IsFinite(ExactFrame) || ExactFrame < -0.01 || ExactFrame > Candidate.NumFrames + 0.01 || FMath::Abs(ExactFrame - static_cast<double>(FMath::RoundToInt(ExactFrame))) > 0.01)
		{
			OutError = TEXT("A named notify is not on the integer frame grid. Prepare an explicitly resampled copy before importing.");
			return false;
		}
		FAnimationAuthoringMarker& Marker = Candidate.Markers.AddDefaulted_GetRef();
		Marker.Id = FGuid::NewGuid();
		Marker.Name = Notify.NotifyName;
		Marker.Frame = FMath::Clamp(FMath::RoundToInt(ExactFrame), 0, Candidate.NumFrames);
	}
	TArray<FAnimationAuthoringClip> Clips;
	Clips.Add(Candidate);
	if (!FAnimationAuthoring::Validate(InBones, Clips, OutError))
	{
		return false;
	}
	OutClip = MoveTemp(Candidate);
	return true;
}

