#pragma once

#include "Animation/Authoring/AnimationAuthoringTypes.h"
#include "Widgets/SCompoundWidget.h"

class SVerticalBox;

struct FAssetAnimationTimelineBindings
{
	TFunction<const FAnimationAuthoringClip*()> ReadClip;
	TFunction<void(TArray<FAnimationAuthoringBone>&)> ReadBones;
	TFunction<FGuid()> ReadBone;
	TFunction<double()> ReadFrame;
	TFunction<FGuid()> ReadLayer;
	TFunction<FGuid()> ReadRevision;
	TFunction<void(FGuid, double, FGuid)> SelectBone;
	TFunction<void(FGuid)> SelectLayer;
	TFunction<void(double)> Scrub;
	TFunction<bool()> IsPlaying;
	TFunction<bool()> CanControlPlayback;
	TFunction<void()> TogglePlayback;
	TFunction<float()> ReadPlaybackRate;
	TFunction<void(float)> SetPlaybackRate;
	TFunction<bool()> CanEditClip;
	TFunction<bool()> CanEditTrack;
	TFunction<bool(const FAnimationAuthoringClip&, const FGuid&, const FText&)> CommitClip;
	TFunction<void(const FString&)> ReportError;
	TFunction<bool()> CanSetKey;
	TFunction<bool()> CanRemoveKey;
	TFunction<void()> EditPose;
	TFunction<void()> SetKey;
	TFunction<void()> RemoveKey;
	TFunction<void()> SavePose;
};

class SAssetAnimationTimelinePanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAnimationTimelinePanel) {}
		SLATE_ARGUMENT(FAssetAnimationTimelineBindings, Bindings)
	SLATE_END_ARGS()

	void Construct(const FArguments& Args);
	void RefreshTracks();

private:
	TSharedRef<SWidget> MakePlayback();
	TSharedRef<SWidget> MakeTiming();
	TSharedRef<SWidget> MakeKeyEditing();
	TSharedRef<SWidget> MakeKeyRanges();
	TSharedRef<SWidget> MakeCurves();
	void MoveKeys(bool bCopy);

	FAssetAnimationTimelineBindings Bindings;
	TSharedPtr<SVerticalBox> Tracks;
	TArray<FAnimationAuthoringBone> CachedBones;
	TArray<TPair<FGuid, FName>> FilteredBones;
	FString TrackSearch;
	int32 KeyFirst = 0;
	int32 KeyLast = 0;
	int32 KeyOffset = 1;
	bool bTracksInitialized = false;
};
