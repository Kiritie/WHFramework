#pragma once

#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "VoxelAssetSelectionDetails.generated.h"

USTRUCT()
struct FVoxelSelectedPartDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "Parent ID"))
	FGuid Parent;

	UPROPERTY(EditAnywhere, Category = "Geometry")
	EVoxelAssetPartVoxelMode VoxelMode = EVoxelAssetPartVoxelMode::FixedGrid;

	UPROPERTY(EditAnywhere, Category = "Geometry")
	FTransform LocalTransform;

	UPROPERTY(EditAnywhere, Category = "Geometry", meta = (DisplayName = "Pivot (Asset Space)"))
	FVector PivotCm = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Geometry")
	double CellSizeCm = 1.0;

	UPROPERTY(EditAnywhere, Category = "Geometry")
	bool bSeparateMesh = false;

	UPROPERTY(EditAnywhere, Category = "Geometry")
	bool bSmoothWeights = true;
};

USTRUCT()
struct FVoxelSelectedBoneDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "Parent ID"))
	FGuid Parent;

	UPROPERTY(EditAnywhere, Category = "Bone")
	FTransform LocalTransform;

	UPROPERTY(EditAnywhere, Category = "Bone")
	FRotator MinimumRotation = FRotator(-180, -180, -180);

	UPROPERTY(EditAnywhere, Category = "Bone")
	FRotator MaximumRotation = FRotator(180, 180, 180);

	UPROPERTY(EditAnywhere, Category = "Bone")
	bool bLimitRotation = false;
};

USTRUCT()
struct FVoxelSelectedPaletteDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Palette")
	FLinearColor Color = FLinearColor::White;

	UPROPERTY(EditAnywhere, Category = "Palette")
	EVoxelAssetSurface Surface = EVoxelAssetSurface::Opaque;

	UPROPERTY(EditAnywhere, Category = "Palette")
	float Roughness = 0.8f;

	UPROPERTY(EditAnywhere, Category = "Palette")
	float Metallic = 0.f;

	UPROPERTY(EditAnywhere, Category = "Palette")
	float Emissive = 0.f;

	UPROPERTY(EditAnywhere, Category = "Palette")
	TSoftObjectPtr<UMaterialInterface> Material;
};

USTRUCT()
struct FVoxelSelectedClipDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Animation")
	bool bLoop = true;

	UPROPERTY(EditAnywhere, Category = "Animation")
	bool bRootMotion = false;

	UPROPERTY(EditAnywhere, Category = "Animation")
	bool bIncludeInBuild = true;

	UPROPERTY(EditAnywhere, Category = "Animation")
	TArray<FAnimationAuthoringLayer> Layers;

	UPROPERTY(EditAnywhere, Category = "Timing")
	int32 FrameRate = 30;

	UPROPERTY(EditAnywhere, Category = "Timing")
	int32 NumFrames = 30;

	UPROPERTY(EditAnywhere, Category = "Timing")
	bool bUsePlaybackRange = false;

	UPROPERTY(EditAnywhere, Category = "Timing")
	int32 PlaybackStartFrame = 0;

	UPROPERTY(EditAnywhere, Category = "Timing")
	int32 PlaybackEndFrame = 30;

	UPROPERTY(EditAnywhere, Category = "Events")
	TArray<FAnimationAuthoringContact> Contacts;

	UPROPERTY(EditAnywhere, Category = "Events")
	TArray<FAnimationAuthoringMarker> Markers;
};

/** Socket and collision shape targets share one exclusive bone-or-mesh attachment. */
USTRUCT()
struct FVoxelSelectedAttachment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Attachment")
	FGuid Target;
};

USTRUCT()
struct FVoxelSelectedSocketDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Socket")
	FVoxelSelectedAttachment Attachment;

	UPROPERTY(EditAnywhere, Category = "Socket")
	FTransform LocalTransform;

	UPROPERTY(EditAnywhere, Category = "Socket", meta = (DisplayAfter = "LocalTransform",
		AllowedClasses = "/Script/WHFramework.ObjectAsset,/Script/WHFramework.VoxelAsset", DisplayThumbnail = "false"))
	TSoftObjectPtr<UAssetBase> PreviewAsset;

	UPROPERTY(EditAnywhere, Category = "Socket", meta = (DisplayName = "AssetSocket", DisplayAfter = "PreviewAsset"))
	FName PreviewSocket;
};

USTRUCT()
struct FVoxelSelectedCollisionDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Collision")
	FVoxelSelectedAttachment Attachment;

	UPROPERTY(EditAnywhere, Category = "Collision")
	FTransform LocalTransform;

	UPROPERTY(EditAnywhere, Category = "Collision")
	FVector ExtentCm = FVector(10);
};

USTRUCT()
struct FVoxelSelectedReferenceDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Image")
	TSoftObjectPtr<UTexture2D> Texture;

	UPROPERTY(EditAnywhere, Category = "Image")
	FTransform LocalTransform;

	UPROPERTY(EditAnywhere, Category = "Image")
	FVector2D SizeCm = FVector2D(100, 100);
};

USTRUCT()
struct FVoxelSelectedPoseDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Pose")
	TArray<FAnimationAuthoringTrack> Tracks;
};

USTRUCT()
struct FVoxelSelectedBoneReference
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "IK")
	FGuid Bone;
};

USTRUCT()
struct FVoxelSelectedIKDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "IK")
	EVoxelRuntimeIKSolver Solver = EVoxelRuntimeIKSolver::Limb;

	UPROPERTY(EditAnywhere, Category = "IK")
	FVoxelSelectedBoneReference StartBone;

	UPROPERTY(EditAnywhere, Category = "IK")
	FVoxelSelectedBoneReference EndBone;
};
