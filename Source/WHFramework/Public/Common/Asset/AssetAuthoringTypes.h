#pragma once

#include "CoreMinimal.h"
#include "Common/Asset/AssetSourceTexture.h"
#include "Common/Animation/AnimationAuthoringTypes.h"
#include "AssetAuthoringTypes.generated.h"

class UAssetBase;
class UTexture2D;

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetSocket
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Socket")
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	FGuid Part;

	UPROPERTY(EditAnywhere, Category = "Socket")
	FTransform LocalTransform = FTransform::Identity;

#if WITH_EDITORONLY_DATA
	UPROPERTY(EditAnywhere, Category = "Socket", meta = (DisplayAfter = "LocalTransform",
		AllowedClasses = "/Script/WHFramework.ObjectAsset,/Script/WHFramework.VoxelAsset", DisplayThumbnail = "false", Untracked))
	TSoftObjectPtr<UAssetBase> PreviewAsset;

	UPROPERTY(EditAnywhere, Category = "Socket", meta = (DisplayName = "AssetSocket", DisplayAfter = "PreviewAsset"))
	FName PreviewSocket;
#endif

	UPROPERTY(EditAnywhere)
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetCollision
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name = TEXT("Collision");

	UPROPERTY(EditAnywhere, Category = "Collision")
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	FGuid Part;

	UPROPERTY(EditAnywhere, Category = "Collision")
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere, Category = "Collision")
	FVector ExtentCm = FVector(10.0);

	UPROPERTY(EditAnywhere)
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetReference
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY()
	FName Name;

	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UTexture2D> Texture;

	UPROPERTY()
	FAssetSourceTexture EmbeddedTexture;

	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
	FVector2D SizeCm = FVector2D(100.0, 100.0);

	UPROPERTY(EditAnywhere)
	bool bVisible = true;

	FName GetName() const
	{
		if (!Name.IsNone()) return Name;
		return EmbeddedTexture.HasPixels() ? EmbeddedTexture.Name : FName(*Texture.GetAssetName());
	}
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPose
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Pose")
	TArray<FAnimationAuthoringTrack> Tracks;
};

UENUM()
enum class EVoxelRuntimeIKSolver : uint8
{
	Limb,
	BoneTransform
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetIKChain
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Default", meta = (DisplayName = "ID"))
	FGuid Id;

	UPROPERTY(EditAnywhere, meta = (DisplayName = "Name"))
	FName Goal;

	// BoneTransform drives EndBone directly; Limb solves the chain from StartBone to EndBone.
	UPROPERTY(EditAnywhere, Category = "IK")
	EVoxelRuntimeIKSolver Solver = EVoxelRuntimeIKSolver::Limb;

	UPROPERTY(EditAnywhere, Category = "IK")
	FGuid StartBone;

	UPROPERTY(EditAnywhere, Category = "IK")
	FGuid EndBone;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelAssetThumbnailFraming
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category="Framing")
	bool bUseCustomBounds = false;

	// Bounds in source mesh space, in centimeters.
	UPROPERTY(EditAnywhere, Category="Framing", meta=(EditCondition="bUseCustomBounds", Units="cm"))
	FVector Center = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category="Framing", meta=(EditCondition="bUseCustomBounds", ClampMin="0.1", Units="cm"))
	FVector HalfExtent = FVector(20);

	UPROPERTY(EditAnywhere, Category="Framing", meta=(ClampMin="0.05", ClampMax="10"))
	float DistanceScale = 1.0f;

	UPROPERTY(EditAnywhere, Category="Framing", meta=(Units="deg"))
	float PitchOffset = 0.0f;

	UPROPERTY(EditAnywhere, Category="Framing", meta=(Units="deg"))
	float YawOffset = 0.0f;
};
