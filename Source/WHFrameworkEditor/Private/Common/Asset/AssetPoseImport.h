#pragma once

#include "CoreMinimal.h"
#include "Common/Asset/AssetAuthoringTypes.h"

class FMenuBuilder;
class SWindow;
struct FVoxelAssetBuild;

namespace AssetPoseImport
{
	FAnimationAuthoringClip MakePreviewClip(const FVoxelAssetPose& Pose);

	void AddMenuEntries(FMenuBuilder& Menu, bool bUsed, bool bCanImport, FSimpleDelegate Toggle, FSimpleDelegate Import);

	void OpenFramePicker(TWeakPtr<SWindow>& Picker, const UObject& Source, const FVoxelAssetBuild& Build, FGuid SourceId,
		TArray<FAnimationAuthoringBone> Bones, FVoxelAssetPose Pose, TFunction<void(const FVoxelAssetPose&)> Preview,
		TFunction<void()> Restore, TFunction<bool(FVoxelAssetPose)> Import);
	void CloseFramePicker(TWeakPtr<SWindow>& Picker);
}
