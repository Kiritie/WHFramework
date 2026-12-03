#pragma once

#include "CoreMinimal.h"
#include "Animation/Authoring/AnimationAuthoringTypes.h"
#include "Asset/Authoring/AssetSourceTexture.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "CharacterSourceData.generated.h"

class UMaterialInterface;

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceWeight
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Bone = INDEX_NONE;

	UPROPERTY()
	float Weight = 0.f;
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceVertex
{
	GENERATED_BODY()

	UPROPERTY()
	FVector3f Position = FVector3f::ZeroVector;

	UPROPERTY()
	TArray<FCharacterSourceWeight> Weights;
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceCorner
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Vertex = INDEX_NONE;

	UPROPERTY()
	FVector3f Normal = FVector3f::UpVector;

	UPROPERTY()
	FVector3f Tangent = FVector3f::ForwardVector;

	UPROPERTY()
	float BinormalSign = 1.f;

	UPROPERTY()
	FLinearColor Color = FLinearColor::White;

	UPROPERTY()
	TArray<FVector2f> UVs;
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceFace
{
	GENERATED_BODY()

	UPROPERTY()
	FIntVector Corners = FIntVector(INDEX_NONE);

	UPROPERTY()
	int32 Material = 0;

	UPROPERTY()
	int32 Part = INDEX_NONE;
};

UENUM()
enum class ECharacterSourceMeshPartKind : uint8
{
	None,
	Mesh,
	Section
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceMeshPart
{
	GENERATED_BODY()

	UPROPERTY()
	FGuid Id;

	UPROPERTY()
	FName Name;

	UPROPERTY()
	ECharacterSourceMeshPartKind Kind = ECharacterSourceMeshPartKind::None;

	UPROPERTY()
	int32 Parent = INDEX_NONE;

	UPROPERTY()
	int32 Material = INDEX_NONE;

	UPROPERTY()
	bool bVisible = true;

	UPROPERTY()
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceBone
{
	GENERATED_BODY()

	UPROPERTY()
	FGuid Id;

	UPROPERTY()
	FName Name;

	UPROPERTY()
	int32 Parent = INDEX_NONE;

	UPROPERTY()
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY()
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceTexture : public FAssetSourceTexture
{
	GENERATED_BODY()
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceMaterial
{
	GENERATED_BODY()

	UPROPERTY()
	FGuid Id;

	UPROPERTY()
	FName Name;

	UPROPERTY()
	FLinearColor BaseColor = FLinearColor::White;

	UPROPERTY()
	float Roughness = 0.5f;

	UPROPERTY()
	float Metallic = 0.f;

	UPROPERTY()
	bool bTwoSided = false;

	UPROPERTY()
	int32 BaseColorTexture = INDEX_NONE;

	UPROPERTY()
	int32 NormalTexture = INDEX_NONE;

	UPROPERTY()
	int32 RoughnessTexture = INDEX_NONE;

	UPROPERTY()
	int32 MetallicTexture = INDEX_NONE;

	UPROPERTY()
	int32 MetallicRoughnessTexture = INDEX_NONE;

	UPROPERTY()
	int32 BaseColorUV = 0;

	UPROPERTY()
	int32 NormalUV = 0;

	UPROPERTY()
	int32 MetallicRoughnessUV = 0;

	UPROPERTY()
	TSoftObjectPtr<UMaterialInterface> SharedMaterial;
};

USTRUCT()
struct WHFRAMEWORK_API FCharacterSourceData
{
	GENERATED_BODY()

	bool Serialize(FArchive& Archive);
	void ClearLegacyOutlinerLocks();

	UPROPERTY()
	TArray<FCharacterSourceVertex> Vertices;

	UPROPERTY()
	TArray<FCharacterSourceCorner> Corners;

	UPROPERTY()
	TArray<FCharacterSourceFace> Faces;

	UPROPERTY()
	TArray<FCharacterSourceMeshPart> Parts;

	UPROPERTY()
	TArray<FCharacterSourceBone> Bones;

	UPROPERTY()
	TArray<FCharacterSourceMaterial> Materials;

	UPROPERTY()
	TArray<FCharacterSourceTexture> Textures;

	UPROPERTY()
	TArray<FAnimationAuthoringClip> Animations;

	UPROPERTY()
	TArray<FVoxelAssetSocket> Sockets;

	UPROPERTY()
	TArray<FVoxelAssetIKChain> RuntimeIKChains;

	UPROPERTY()
	TArray<FVoxelAssetCollision> Collision;

	UPROPERTY()
	TArray<FVoxelAssetPose> Poses;
};

template <>
struct TStructOpsTypeTraits<FCharacterSourceData> : TStructOpsTypeTraitsBase2<FCharacterSourceData>
{
	enum
	{
		WithSerializer = true
	};
};
