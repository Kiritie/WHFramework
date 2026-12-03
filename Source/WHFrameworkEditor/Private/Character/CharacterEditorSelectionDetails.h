#pragma once

#include "CoreMinimal.h"
#include "Animation/Authoring/AnimationAuthoringTypes.h"
#include "Engine/Texture.h"
#include "CharacterEditorSelectionDetails.generated.h"

class UMaterialInterface;

USTRUCT()
struct FCharacterLocalReference
{
	GENERATED_BODY()

	UPROPERTY()
	FGuid Owner;

	UPROPERTY()
	FGuid Entry;
};

USTRUCT()
struct FCharacterClipDetails
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, Category = "Animation")
	bool bLoop = true;

	UPROPERTY(EditAnywhere, Category = "Animation")
	bool bRootMotion = false;

	UPROPERTY(EditAnywhere, Category = "Animation")
	bool bIncludeInBuild = true;

	UPROPERTY(EditAnywhere, Category = "Timing", meta = (ClampMin = "1", ClampMax = "240"))
	int32 FrameRate = 30;

	UPROPERTY(EditAnywhere, Category = "Timing", meta = (ClampMin = "1", ClampMax = "18000"))
	int32 NumFrames = 30;

	UPROPERTY(EditAnywhere, Category = "Timing")
	bool bUsePlaybackRange = false;

	UPROPERTY(EditAnywhere, Category = "Timing", meta = (EditCondition = "bUsePlaybackRange", ClampMin = "0"))
	int32 PlaybackStartFrame = 0;

	UPROPERTY(EditAnywhere, Category = "Timing", meta = (EditCondition = "bUsePlaybackRange", ClampMin = "0"))
	int32 PlaybackEndFrame = 30;

	UPROPERTY(EditAnywhere, Category = "Events")
	TArray<FAnimationAuthoringMarker> Markers;

	UPROPERTY(EditAnywhere, Category = "Events")
	TArray<FAnimationAuthoringContact> Contacts;
};

USTRUCT()
struct FCharacterMeshPartDetails
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(VisibleAnywhere, Category = "Default")
	FGuid Parent;

	UPROPERTY(VisibleAnywhere, Category = "Mesh")
	FText Kind;

	UPROPERTY(EditAnywhere, Category = "Mesh")
	FCharacterLocalReference Material;

	UPROPERTY(VisibleAnywhere, Category = "Mesh")
	int32 Triangles = 0;

	UPROPERTY(VisibleAnywhere, Category = "Mesh")
	bool bVisible = true;

};

USTRUCT()
struct FCharacterBoneDetails
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(VisibleAnywhere, Category = "Default")
	FGuid Parent;

	UPROPERTY(EditAnywhere, Category = "Bone")
	FTransform LocalTransform = FTransform::Identity;

};

USTRUCT()
struct FCharacterMaterialDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(VisibleAnywhere, Category = "Default")
	int32 SlotIndex = INDEX_NONE;

	UPROPERTY(EditAnywhere, Category = "Material")
	FLinearColor BaseColor = FLinearColor::White;

	UPROPERTY(EditAnywhere, Category = "Material", meta = (ClampMin = "0", ClampMax = "1"))
	float Roughness = 0.5f;

	UPROPERTY(EditAnywhere, Category = "Material", meta = (ClampMin = "0", ClampMax = "1"))
	float Metallic = 0.0f;

	UPROPERTY(EditAnywhere, Category = "Material")
	bool bTwoSided = false;

	UPROPERTY(EditAnywhere, Category = "Material")
	TSoftObjectPtr<UMaterialInterface> SharedMaterial;

	UPROPERTY(EditAnywhere, Category = "Images")
	FCharacterLocalReference BaseColorImage;

	UPROPERTY(EditAnywhere, Category = "Images")
	FCharacterLocalReference NormalImage;

	UPROPERTY(EditAnywhere, Category = "Images")
	FCharacterLocalReference RoughnessImage;

	UPROPERTY(EditAnywhere, Category = "Images")
	FCharacterLocalReference MetallicImage;

	UPROPERTY(EditAnywhere, Category = "Images")
	FCharacterLocalReference MetallicRoughnessImage;
};

USTRUCT()
struct FCharacterImageDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(VisibleAnywhere, Category = "Default")
	int32 ImageIndex = INDEX_NONE;

	UPROPERTY(VisibleAnywhere, Category = "Image")
	FText Kind;

	UPROPERTY(VisibleAnywhere, Category = "Image")
	int32 Width = 0;

	UPROPERTY(VisibleAnywhere, Category = "Image")
	int32 Height = 0;

	UPROPERTY(VisibleAnywhere, Category = "Image")
	TEnumAsByte<ETextureSourceFormat> Format = TSF_Invalid;

	UPROPERTY(EditAnywhere, Category = "Image")
	bool bSRGB = true;

	UPROPERTY(EditAnywhere, Category = "Image")
	TEnumAsByte<TextureCompressionSettings> Compression = TC_Default;

	UPROPERTY(VisibleAnywhere, Category = "Image")
	bool bVisible = true;
};
