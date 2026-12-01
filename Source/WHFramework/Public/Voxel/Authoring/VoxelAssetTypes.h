#pragma once

#include "CoreMinimal.h"
#include "Animation/Authoring/AnimationAuthoringTypes.h"
#include "VoxelAssetTypes.generated.h"

class UMaterialInterface;
class USkeleton;
class UTexture2D;

UENUM()
enum class EVoxelAssetRenderMode : uint8
{
	None = 0 UMETA(Hidden),
	Pixel,
	LowPoly UMETA(DisplayName = "Low Poly")
};

UENUM()
enum class EVoxelAssetSurface : uint8
{
	None = 0,
	Opaque,
	Metal,
	Emissive,
	Translucent
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetWeight
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	float Weight = 1.0f;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetSurfaceVertex
{
	GENERATED_BODY()

	UPROPERTY()
	FVector PositionCm = FVector::ZeroVector;

	UPROPERTY()
	FVector Normal = FVector::UpVector;

	UPROPERTY()
	FVector2D UV = FVector2D::ZeroVector;

	UPROPERTY()
	FColor Color = FColor::White;

	UPROPERTY()
	TArray<FVoxelAssetWeight> Weights;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPolygonSurface
{
	GENERATED_BODY()

	UPROPERTY()
	FGuid Palette;

	UPROPERTY()
	TArray<FVoxelAssetSurfaceVertex> Vertices;

	// 零基索引，按右手叉积朝向外法线。每三个索引描述一个三角面。
	UPROPERTY()
	TArray<int32> Indices;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetCell
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FIntVector Position = FIntVector::ZeroValue;

	UPROPERTY(EditAnywhere)
	FGuid Palette;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetWeight> Weights;
};

/** An axis-aligned voxel in part-local centimeters, independent of the editing grid. */
USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetCuboid
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FVector MinimumCm = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector SizeCm = FVector::OneVector;

	UPROPERTY(EditAnywhere)
	FGuid Palette;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetWeight> Weights;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPalette
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	FLinearColor Color = FLinearColor::White;

	UPROPERTY(EditAnywhere)
	EVoxelAssetSurface Surface = EVoxelAssetSurface::Opaque;

	UPROPERTY(EditAnywhere)
	float Roughness = 0.8f;

	UPROPERTY(EditAnywhere)
	float Metallic = 0.0f;

	UPROPERTY(EditAnywhere)
	float Emissive = 0.0f;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;

	// Optional existing material. If unset, the builder creates a vertex-color material.
	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UMaterialInterface> Material;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPart
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FGuid Parent;

	UPROPERTY(EditAnywhere)
	FName Name;

	// Cell positions denote local cell minimum corners; this transform places the part in its parent.
	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	/** Part pivot in asset-local centimeters; zero is the asset origin. */
	UPROPERTY(EditAnywhere, meta = (DisplayName = "Pivot (Asset Space)"))
	FVector PivotCm = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	double CellSizeCm = 1.0;

	UPROPERTY(EditAnywhere)
	bool bVisible = true;

	// Bake this part separately rather than including it in the combined body.
	UPROPERTY(EditAnywhere)
	bool bSeparateMesh = false;

	UPROPERTY(EditAnywhere)
	bool bSmoothWeights = true;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetCell> Cells;

	// Retains the representation when the last variable-size voxel is erased.
	UPROPERTY()
	bool bVariableSizeVoxels = false;

	// New variable-size voxels use centimeters in part-local space. Legacy cells remain readable.
	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetCuboid> Cuboids;

	// 低多边形源的部件局部顶点，坐标单位为厘米。
	UPROPERTY()
	FVoxelAssetPolygonSurface PolygonSurface;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetSocket
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	FGuid Part;

	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetCollision
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name = TEXT("Collision");

	UPROPERTY(EditAnywhere)
	FGuid Bone;

	UPROPERTY(EditAnywhere)
	FGuid Part;

	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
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

	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UTexture2D> Texture;

	UPROPERTY(EditAnywhere)
	FTransform LocalTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
	FVector2D SizeCm = FVector2D(100.0, 100.0);

	UPROPERTY(EditAnywhere)
	bool bVisible = true;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPose
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringTrack> Tracks;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetPaths
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FString Meshes;

	UPROPERTY(EditAnywhere)
	FString Materials;

	UPROPERTY(EditAnywhere)
	FString Animations;

	UPROPERTY(EditAnywhere)
	FString Textures;

	UPROPERTY(EditAnywhere)
	FString DataAssets;

	// Content mount path for PNG sources, under the source asset's owning module.
	UPROPERTY(EditAnywhere)
	FString IconSources;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetLOD
{
	GENERATED_BODY()

	// LOD0 is retained. Derived triangle ratios relative to LOD0 must strictly decrease.
	UPROPERTY(EditAnywhere)
	TArray<float> StaticTriangleRatios;

	// Screen size thresholds corresponding to the ratios; must strictly decrease.
	UPROPERTY(EditAnywhere)
	TArray<float> StaticScreenSizes;

	UPROPERTY(EditAnywhere, meta = (ClampMin = "1", ClampMax = "10000"))
	int32 ExpectedInstances = 1;

	UPROPERTY(EditAnywhere, meta = (ClampMin = "1"))
	int32 TriangleBudget = 1000000;

	UPROPERTY(EditAnywhere, meta = (ClampMin = "1"))
	int32 SectionBudget = 1000;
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

	UPROPERTY(VisibleAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere, meta = (DisplayName = "Name"))
	FName Goal;

	// BoneTransform drives EndBone directly; Limb solves the chain from StartBone to EndBone.
	UPROPERTY(EditAnywhere)
	EVoxelRuntimeIKSolver Solver = EVoxelRuntimeIKSolver::Limb;

	UPROPERTY(EditAnywhere)
	FGuid StartBone;

	UPROPERTY(EditAnywhere)
	FGuid EndBone;

	UPROPERTY(EditAnywhere)
	bool bLocked = false;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetData
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	FName Name;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetPalette> Palette;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetPart> Parts;

	// If set, bone names, parents and reference poses must match. Retargeting is not automatic.
	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<USkeleton> Skeleton;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringBone> Bones;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetIKChain> RuntimeIKChains;

	UPROPERTY(EditAnywhere)
	TArray<FAnimationAuthoringClip> Clips;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetPose> Poses;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetSocket> Sockets;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetCollision> Collision;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetReference> References;

	UPROPERTY(EditAnywhere)
	FVoxelAssetPaths Paths;

	UPROPERTY(EditAnywhere)
	FVoxelAssetLOD LOD;

	/** Include the voxel world's height-weighted wind in static mesh Build products. */
	UPROPERTY(EditAnywhere, Category="Build")
	bool bStaticFoliageWind = false;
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

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetProduct
{
	GENERATED_BODY()

	// Stable source, part or animation identity. Kind identifies the product type.
	UPROPERTY(VisibleAnywhere)
	FGuid Source;

	UPROPERTY(VisibleAnywhere)
	FName Kind;

	UPROPERTY(VisibleAnywhere)
	FSoftObjectPath Asset;

	// Hash of generated packages and sidecars; empty for reused external assets.
	UPROPERTY(VisibleAnywhere)
	FString PackageHash;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetBuild
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere)
	FGuid SourceId;

	UPROPERTY(VisibleAnywhere)
	FGuid Id;

	UPROPERTY(VisibleAnywhere)
	FString SourceHash;

	UPROPERTY(VisibleAnywhere)
	TArray<FVoxelAssetProduct> Products;

	// Generated products removed from the active build retain their identity for later reuse.
	UPROPERTY()
	TArray<FVoxelAssetProduct> RetiredProducts;

	// Persistent source files relative to the project directory, including the icon PNG.
	UPROPERTY(VisibleAnywhere)
	TArray<FString> SourceFiles;

	UPROPERTY(VisibleAnywhere)
	TMap<FString, FString> SourceHashes;

	UPROPERTY(VisibleAnywhere)
	TArray<FString> Warnings;

	UPROPERTY(VisibleAnywhere)
	bool bSaved = false;

	const FVoxelAssetProduct* FindProduct(const FGuid& InSource, FName InKind) const
	{
		return Products.FindByPredicate([&InSource, InKind](const FVoxelAssetProduct& Product)
		{
			return Product.Source == InSource && Product.Kind == InKind;
		});
	}

	FVoxelAssetProduct* FindProduct(const FGuid& InSource, FName InKind)
	{
		return const_cast<FVoxelAssetProduct*>(static_cast<const FVoxelAssetBuild*>(this)->FindProduct(InSource, InKind));
	}
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetGenerationRecord
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere)
	FGuid Id;

	UPROPERTY(VisibleAnywhere)
	int32 ProtocolVersion = 1;

	UPROPERTY(VisibleAnywhere)
	FString ToolVersion;

	UPROPERTY(VisibleAnywhere)
	FString ServiceEndpoint;

	UPROPERTY(VisibleAnywhere)
	FName Scope;

	UPROPERTY(VisibleAnywhere)
	FGuid ScopeId;

	UPROPERTY(VisibleAnywhere)
	TArray<FIntVector> Selection;

	UPROPERTY(VisibleAnywhere)
	FString Prompt;

	UPROPERTY(VisibleAnywhere)
	FString Model;

	UPROPERTY(VisibleAnywhere)
	FString RequestId;

	UPROPERTY(VisibleAnywhere)
	FString InputHash;

	UPROPERTY(VisibleAnywhere)
	FString OutputHash;

	UPROPERTY(VisibleAnywhere)
	FString OperationsJson;

	UPROPERTY(VisibleAnywhere)
	FDateTime AcceptedAt;
};
