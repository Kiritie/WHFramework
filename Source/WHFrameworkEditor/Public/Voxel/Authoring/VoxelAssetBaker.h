#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

class UAnimSequence;
class UMaterial;
class UMaterialInterface;
class USkeleton;
class UVoxelAsset;

class WHFRAMEWORKEDITOR_API FVoxelAssetBaker
{
public:
	static bool Build(const FVoxelAssetData& InData, const FString& InSourceHash, const FGuid& InBuildId,
		TFunctionRef<bool()> InIsCancelled, FVoxelAssetBuild& OutBuild, FString& OutError,
		const FVoxelAssetThumbnailFraming& InIconFraming = {});
	static UObject* CreateLODPreview(const FVoxelAssetData& Data, FString& Error);
	static FString SourceFingerprint(const UVoxelAsset& InSource);
	static FString SourceFingerprint(const FVoxelAssetData& InData,
		const FVoxelAssetThumbnailFraming& InIconFraming = {});
	// 只读取正式 manifest 与产物；不要求 Saved 中的恢复记录，不重建或保存资产。
	// Commit can verify old packages for backup even when the new build needs to repair their references.
	static bool ValidateProducts(const FVoxelAssetBuild& InBuild, FString& OutError, const UVoxelAsset* InOwner = nullptr,
		bool bValidateSkeletalReferences = true);
	static FString PackageHash(const FString& InPackageName);
	static FString FileHash(const FString& InFilename);
	static FName GetProductSourceName(const FVoxelAssetData& Data, const FVoxelAssetProduct& Product);
	static bool ImportSkeleton(const USkeleton& InSkeleton, TArray<FAnimationAuthoringBone>& OutBones, FString& OutError);
	static bool ImportSequence(const UAnimSequence& InSequence, const TArray<FAnimationAuthoringBone>& InBones, FAnimationAuthoringClip& OutClip, FString& OutError);
	// 预览与最终烘焙共享材质语义。为空的 Outer 使用 transient 包，不写磁盘。
	static UMaterialInterface* CreateMaterial(const FVoxelAssetPalette& InPalette, UObject* InOuter, FName InName,
		bool bInPersistent, FString& OutError, bool bInFoliageWind = false);
	static void AddFoliageWind(UMaterial& InMaterial);

private:
	friend class FVoxelAssetBuildJob;
};
