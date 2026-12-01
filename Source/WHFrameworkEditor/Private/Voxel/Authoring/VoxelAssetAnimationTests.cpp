#include "Animation/Authoring/AnimationAuthoring.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

namespace VoxelAssetAnimationTests
{
	FAnimationAuthoringBone MakeBone(FName InName, const FGuid& InParent, const FVector& InPosition)
	{
		FAnimationAuthoringBone Bone;
		Bone.Id = FGuid::NewGuid();
		Bone.Name = InName;
		Bone.Parent = InParent;
		Bone.LocalTransform = FTransform(InPosition);
		return Bone;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAnimationSamplingTest, "WHFramework.VoxelAsset.Animation.SamplingAndTiming", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAnimationSamplingTest::RunTest(const FString& InParameters)
{
	using namespace VoxelAssetAnimationTests;
	TArray<FAnimationAuthoringBone> Bones;
	Bones.Add(MakeBone(TEXT("root"), FGuid(), FVector::ZeroVector));
	Bones.Add(MakeBone(TEXT("tip"), Bones[0].Id, FVector(10.0, 0.0, 0.0)));
	FAnimationAuthoringClip Clip;
	Clip.Id = FGuid::NewGuid();
	Clip.Name = TEXT("Turn");
	Clip.NumFrames = 10;
	FAnimationAuthoringTrack& Track = Clip.Tracks.AddDefaulted_GetRef();
	Track.Bone = Bones[0].Id;
	FAnimationAuthoringKey Start;
	Start.LocalTransform = FTransform(FRotator(0.0, 170.0, 0.0), FVector::ZeroVector);
	FAnimationAuthoringKey End;
	End.Frame = 10;
	End.LocalTransform = FTransform(FRotator(0.0, -170.0, 0.0), FVector(10.0, 0.0, 0.0));
	Track.Keys = {Start, End};
	FString Error;
	FAnimationAuthoringRig Rig;
	if (!TestTrue(TEXT("Compile a parent-first rig"), FAnimationAuthoring::CompileRig(Bones, Rig, Error)))
	{
		return false;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	if (!TestTrue(TEXT("Linear midpoint translates halfway"), FAnimationAuthoring::Evaluate(Rig, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 5.0, 0.0001)))
	{
		return false;
	}
	TestTrue(TEXT("Quaternion interpolation crosses the short 20-degree arc"), FMath::Abs(Local[0].Rotator().Yaw) > 179.0);
	TestTrue(TEXT("FK applies the parent rotation and translation"), Component[1].GetTranslation().Equals(FVector(-5.0, 0.0, 0.0), 0.001));
	Track.Keys[0].Interpolation = EAnimationAuthoringInterpolation::Step;
	TestTrue(TEXT("Step retains its left key until the next key"), FAnimationAuthoring::Evaluate(Rig, &Clip, 9.5, Local, Component, Error) && FMath::IsNearlyZero(Local[0].GetTranslation().X));
	TestTrue(TEXT("The final frame samples its explicit endpoint"), FAnimationAuthoring::Evaluate(Rig, &Clip, 10.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 10.0, 0.0001));
	Track.Keys[0].Interpolation = EAnimationAuthoringInterpolation::Smooth;
	TestTrue(TEXT("Smooth has eased quarter-interval timing"), FAnimationAuthoring::Evaluate(Rig, &Clip, 2.5, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 1.5625, 0.0001));
	TestTrue(TEXT("Retime moves the endpoint and duration together"), FAnimationAuthoring::Retime(Clip, 20, Error) && Clip.NumFrames == 20 && Clip.Tracks[0].Keys.Last().Frame == 20);
	TestFalse(TEXT("Moving a key onto another key is rejected"), FAnimationAuthoring::MoveKeys(Clip, Bones[0].Id, 0, 0, 20, false, Error));
	TestEqual(TEXT("Rejected move preserves the original first key"), Clip.Tracks[0].Keys[0].Frame, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAnimationPoseTest, "WHFramework.VoxelAsset.Animation.MirrorAndIK", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAnimationPoseTest::RunTest(const FString& InParameters)
{
	using namespace VoxelAssetAnimationTests;
	TArray<FAnimationAuthoringBone> Bones;
	Bones.Add(MakeBone(TEXT("root"), FGuid(), FVector::ZeroVector));
	Bones.Add(MakeBone(TEXT("left"), Bones[0].Id, FVector(0.0, 10.0, 0.0)));
	Bones.Add(MakeBone(TEXT("right"), Bones[0].Id, FVector(0.0, -10.0, 0.0)));
	FAnimationAuthoringRig Rig;
	FString Error;
	if (!TestTrue(TEXT("Compile mirror rig"), FAnimationAuthoring::CompileRig(Bones, Rig, Error)))
	{
		return false;
	}
	TArray<FTransform> Reference;
	TArray<FTransform> Component;
	FAnimationAuthoring::Evaluate(Rig, nullptr, 0.0, Reference, Component, Error);
	TMap<FGuid, FGuid> Pairs;
	Pairs.Add(Bones[1].Id, Bones[2].Id);
	Pairs.Add(Bones[2].Id, Bones[1].Id);
	TArray<FTransform> Mirrored;
	TestTrue(TEXT("Mirroring the reference pose preserves the root"), FAnimationAuthoring::MirrorPose(Rig, Pairs, Reference, Mirrored, Error) && Mirrored[0].Equals(Reference[0], 0.001));
	TArray<FTransform> Authored = Reference;
	Authored[1] = FTransform(FRotator(0.0, 30.0, 0.0), FVector(0.0, 10.0, 5.0));
	if (TestTrue(TEXT("Mirror an authored left-side pose"), FAnimationAuthoring::MirrorPose(Rig, Pairs, Authored, Mirrored, Error)))
	{
		TestTrue(TEXT("The right counterpart receives the left height"), FMath::IsNearlyEqual(Mirrored[2].GetTranslation().Z, 5.0, 0.001));
		TArray<FTransform> Restored;
		if (TestTrue(TEXT("Mirror a second time"), FAnimationAuthoring::MirrorPose(Rig, Pairs, Mirrored, Restored, Error)))
		{
			for (int32 BoneIndex = 0; BoneIndex < Authored.Num(); ++BoneIndex)
			{
				TestTrue(TEXT("Two mirrors recover the authored pose"), Restored[BoneIndex].Equals(Authored[BoneIndex], 0.001));
			}
		}
	}
	Bones[1].LocalTransform = FTransform(FVector(10.0, 0.0, 0.0));
	Bones[2].Parent = Bones[1].Id;
	Bones[2].LocalTransform = FTransform(FVector(10.0, 0.0, 0.0));
	TArray<FTransform> Local;
	FAnimationAuthoring::Evaluate(Bones, nullptr, 0.0, Local, Component, Error);
	const FVector Target(10.0, 10.0, 0.0);
	TestTrue(TEXT("Solve a reachable two-link target"), FAnimationAuthoring::SolvePosition(Bones, Bones[2].Id, 2, Target, 1.0f, Local, Error));
	TestTrue(TEXT("Solved endpoint reaches the target within 0.1 cm"), FAnimationAuthoring::MakeComponentPose(Bones, Local, Component, Error) && Component[2].GetTranslation().Equals(Target, 0.1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAnimationValidationTest, "WHFramework.VoxelAsset.Animation.Validation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAnimationValidationTest::RunTest(const FString& InParameters)
{
	using namespace VoxelAssetAnimationTests;
	TArray<FAnimationAuthoringBone> Bones;
	Bones.Add(MakeBone(TEXT("root"), FGuid(), FVector::ZeroVector));
	Bones.Add(MakeBone(TEXT("child"), Bones[0].Id, FVector(10.0, 0.0, 0.0)));
	FAnimationAuthoringClip Clip;
	Clip.Id = FGuid::NewGuid();
	Clip.Name = TEXT("Validation");
	FAnimationAuthoringTrack& Track = Clip.Tracks.AddDefaulted_GetRef();
	Track.Bone = Bones[0].Id;
	FAnimationAuthoringKey& Key = Track.Keys.AddDefaulted_GetRef();
	Key.Interpolation = static_cast<EAnimationAuthoringInterpolation>(255);
	FString Error;
	TestFalse(TEXT("Reject an unknown interpolation enum"), FAnimationAuthoring::Validate(Bones, {Clip}, Error));
	Key.Interpolation = EAnimationAuthoringInterpolation::Linear;
	FAnimationAuthoringContact& Contact = Clip.Contacts.AddDefaulted_GetRef();
	Contact.Id = FGuid::NewGuid();
	Contact.Bone = Bones[1].Id;
	Contact.Type = static_cast<EAnimationAuthoringConstraint>(255);
	TestFalse(TEXT("Reject an unknown constraint enum"), FAnimationAuthoring::Validate(Bones, {Clip}, Error));
	Bones[0].LocalTransform.SetScale3D(FVector(1.0e20));
	Bones[1].LocalTransform.SetScale3D(FVector(1.0e20));
	FAnimationAuthoringRig Rig;
	TestFalse(TEXT("Reject cumulative reference scale outside float storage"), FAnimationAuthoring::CompileRig(Bones, Rig, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAnimationLayersTest, "WHFramework.VoxelAsset.Animation.LayersAndTangents", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAnimationLayersTest::RunTest(const FString& InParameters)
{
	using namespace VoxelAssetAnimationTests;
	TArray<FAnimationAuthoringBone> Bones = { MakeBone(TEXT("root"), FGuid(), FVector::ZeroVector) };
	FAnimationAuthoringClip Clip;
	Clip.Id = FGuid::NewGuid();
	Clip.Name = TEXT("Layered");
	Clip.NumFrames = 10;
	FAnimationAuthoringKey First;
	First.Interpolation = EAnimationAuthoringInterpolation::CubicHermite;
	First.LeaveTranslationTangent = FVector(2.0, 0.0, 0.0);
	FAnimationAuthoringKey Last;
	Last.Frame = 10;
	Last.LocalTransform = FTransform(FVector(10.0, 0.0, 0.0));
	FString Error;
	TestTrue(TEXT("Set cubic first key"), FAnimationAuthoring::SetKey(Clip, Bones[0].Id, First, Error));
	TestTrue(TEXT("Set last key"), FAnimationAuthoring::SetKey(Clip, Bones[0].Id, Last, Error));
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	TestTrue(TEXT("Authored tangent changes midpoint"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 7.5, 0.001));
	FAnimationAuthoringLayer Layer;
	Layer.Id = FGuid::NewGuid();
	Layer.Name = TEXT("Upper");
	Layer.Weight = 0.5f;
	Clip.Layers.Add(Layer);
	FAnimationAuthoringKey LayerKey;
	LayerKey.LocalTransform = FTransform(FVector(20.0, 0.0, 0.0));
	TestTrue(TEXT("Set independent layer key"), FAnimationAuthoring::SetLayerKey(Clip, Layer.Id, Bones[0].Id, LayerKey, Error));
	TestTrue(TEXT("Layer source validates"), FAnimationAuthoring::Validate(Bones, { Clip }, Error));
	TestTrue(TEXT("Override blends evaluated base"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 13.75, 0.001));
	Clip.Layers[0].Blend = EAnimationAuthoringLayerBlend::Additive;
	TestTrue(TEXT("Additive uses reference-relative delta"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 17.5, 0.001));
	Clip.Layers[0].bMuted = true;
	TestTrue(TEXT("Mute preserves base tracks"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 7.5, 0.001));
	Clip.Layers[0].bLocked = true;
	TestFalse(TEXT("Locked layer rejects edits"), FAnimationAuthoring::SetLayerKey(Clip, Layer.Id, Bones[0].Id, LayerKey, Error));
	TestFalse(TEXT("Locked layer rejects retime"), FAnimationAuthoring::Retime(Clip, 20, Error));
	Clip.Layers[0].bLocked = false;
	TestTrue(TEXT("Copy keys on the selected layer"), FAnimationAuthoring::MoveKeys(Clip, Bones[0].Id, 0, 0, 3, true, Error, Layer.Id));
	TestTrue(TEXT("Move keys on the selected layer"), FAnimationAuthoring::MoveKeys(Clip, Bones[0].Id, 3, 3, 1, false, Error, Layer.Id));
	TestEqual(TEXT("Layer key moves to frame four"), Clip.Layers[0].Tracks[0].Keys.Last().Frame, 4);
	TestEqual(TEXT("Base track remains at its original key count"), Clip.Tracks[0].Keys.Num(), 2);
	TestEqual(TEXT("Base track retains its last frame"), Clip.Tracks[0].Keys.Last().Frame, 10);
	Clip.Layers[0].bLocked = true;
	TestFalse(TEXT("Locked layer rejects key range edits"), FAnimationAuthoring::MoveKeys(Clip, Bones[0].Id, 4, 4, 1, false, Error, Layer.Id));
	TestEqual(TEXT("Rejected edit preserves layer frame"), Clip.Layers[0].Tracks[0].Keys.Last().Frame, 4);
	Clip.Layers[0].bLocked = false;
	TestTrue(TEXT("Author playback interval"), FAnimationAuthoring::SetPlaybackRange(Clip, true, 2, 8, Error));
	TestTrue(TEXT("Playback loops within interval"), FMath::IsNearlyEqual(FAnimationAuthoring::MapPlaybackFrame(Clip, 9.0), 3.0, 0.001));
	TestTrue(TEXT("Retime layers and tangents"), FAnimationAuthoring::Retime(Clip, 20, Error));
	TestEqual(TEXT("Playback range retimed"), Clip.PlaybackStartFrame, 4);
	TestTrue(TEXT("Per-frame tangent rescales"), FMath::IsNearlyEqual(Clip.Tracks[0].Keys[0].LeaveTranslationTangent.X, 1.0, 0.001));
	TestTrue(TEXT("Retimed curve keeps pose"), FAnimationAuthoring::Evaluate(Bones, &Clip, 10.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 7.5, 0.001));
	Clip.Layers[0].BoneMask.Add(FGuid::NewGuid());
	TestFalse(TEXT("Unknown masked bone rejected"), FAnimationAuthoring::Validate(Bones, { Clip }, Error));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAnimationLayerBoundaryTest, "WHFramework.VoxelAsset.Animation.LayerBoundaries", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAnimationLayerBoundaryTest::RunTest(const FString& InParameters)
{
	using namespace VoxelAssetAnimationTests;
	TArray<FAnimationAuthoringBone> Bones = { MakeBone(TEXT("root"), FGuid(), FVector(10.0, 0.0, 0.0)) };
	FAnimationAuthoringClip Clip;
	Clip.Id = FGuid::NewGuid();
	Clip.Name = TEXT("Boundary");
	Clip.NumFrames = 10;
	FString Error;
	FAnimationAuthoringLayer Additive;
	Additive.Id = FGuid::NewGuid();
	Additive.Name = TEXT("ReferenceDelta");
	Additive.Blend = EAnimationAuthoringLayerBlend::Additive;
	Clip.Layers.Add(Additive);
	FAnimationAuthoringKey Key;
	Key.LocalTransform = Bones[0].LocalTransform;
	TestTrue(TEXT("Set reference-neutral additive key"), FAnimationAuthoring::SetLayerKey(Clip, Additive.Id, Bones[0].Id, Key, Error));
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	TestTrue(TEXT("Reference key contributes no additive translation"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && Local[0].Equals(Bones[0].LocalTransform));
	Key.LocalTransform.SetTranslation(FVector(14.0, 0.0, 0.0));
	TestTrue(TEXT("Set additive delta"), FAnimationAuthoring::SetLayerKey(Clip, Additive.Id, Bones[0].Id, Key, Error));
	FAnimationAuthoringLayer Override;
	Override.Id = FGuid::NewGuid();
	Override.Name = TEXT("SoloOverride");
	Override.bSolo = true;
	Clip.Layers.Add(Override);
	Key.LocalTransform.SetTranslation(FVector(20.0, 0.0, 0.0));
	TestTrue(TEXT("Set solo override"), FAnimationAuthoring::SetLayerKey(Clip, Override.Id, Bones[0].Id, Key, Error));
	TestTrue(TEXT("Solo layer excludes the other layer"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 20.0, 0.001));
	Clip.Layers[1].bMuted = true;
	TestTrue(TEXT("Muted solo does not suppress other layers"), FAnimationAuthoring::Evaluate(Bones, &Clip, 5.0, Local, Component, Error) && FMath::IsNearlyEqual(Local[0].GetTranslation().X, 14.0, 0.001));
	TestTrue(TEXT("Set playback interval"), FAnimationAuthoring::SetPlaybackRange(Clip, true, 2, 8, Error));
	Clip.bLoop = false;
	TestEqual(TEXT("Nonloop clamps before interval"), FAnimationAuthoring::MapPlaybackFrame(Clip, -1.0), 2.0);
	TestEqual(TEXT("Nonloop clamps after interval"), FAnimationAuthoring::MapPlaybackFrame(Clip, 99.0), 8.0);
	Clip.bLoop = true;
	TestEqual(TEXT("Reverse wrap stays in interval"), FAnimationAuthoring::MapPlaybackFrame(Clip, 1.0), 7.0);
	TestTrue(TEXT("Disable interval ignores stale UI endpoints"), FAnimationAuthoring::SetPlaybackRange(Clip, false, 100, 100, Error));
	TestEqual(TEXT("Disable interval restores full duration"), Clip.PlaybackEndFrame, 10);
	Clip.Layers[0].Tracks[0].Keys[0].LeaveTranslationTangent = FVector(1000000.0, 0.0, 0.0);
	TestFalse(TEXT("Reject retime producing excessive tangent"), FAnimationAuthoring::Retime(Clip, 1, Error));
	TestEqual(TEXT("Rejected retime preserves duration"), Clip.NumFrames, 10);
	TestEqual(TEXT("Rejected retime preserves original tangent"), Clip.Layers[0].Tracks[0].Keys[0].LeaveTranslationTangent.X, 1000000.0);
	FAnimationAuthoringTrack Curve;
	FAnimationAuthoringKey Start;
	Start.Interpolation = EAnimationAuthoringInterpolation::CubicHermite;
	Start.LocalTransform.SetRotation(FRotator(0.0, 170.0, 0.0).Quaternion());
	FAnimationAuthoringKey End = Start;
	End.Frame = 10;
	End.LocalTransform.SetRotation(FRotator(0.0, -170.0, 0.0).Quaternion());
	Curve.Keys = { Start, End };
	TestTrue(TEXT("Cubic rotation unwraps the short arc"), FMath::Abs(FAnimationAuthoring::SampleTrack(Curve, 5.0, FTransform::Identity).Rotator().Yaw) > 179.0);
	Start.LeaveScaleTangent = FVector(-100.0);
	Curve.Keys[0] = Start;
	TestTrue(TEXT("Cubic scale overshoot remains nonsingular"), FAnimationAuthoring::IsFiniteTransform(FAnimationAuthoring::SampleTrack(Curve, 5.0, FTransform::Identity)));
	return true;
}

#endif
