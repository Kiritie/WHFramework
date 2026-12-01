#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

struct FVoxelAssetPolygonPartRange
{
	FGuid Part;
	int32 FirstIndex = 0;
	int32 IndexCount = 0;
	int32 FirstVertex = 0;
};

struct FVoxelAssetPolygonHit
{
	FGuid Part;
	FIntVector Vertices = FIntVector(INDEX_NONE);
	FVector Position = FVector::ZeroVector;
	double Distance = TNumericLimits<double>::Max();
};

struct WHFRAMEWORKEDITOR_API FVoxelAssetMeshSection
{
	FGuid Palette;
	TArray<FVector> Positions;
	TArray<int32> Indices;
	TArray<FVector> Normals;
	TArray<FVector2D> UVs;
	TArray<FLinearColor> Colors;
	TArray<TArray<FVoxelAssetWeight>> Weights;
	TArray<FVoxelAssetPolygonPartRange> PolygonParts;

	// The accessor supplies the matching section's current vertex positions, including any skin deformation.
	void TracePolygonParts(const FVector& InOrigin, const FVector& InDirection, bool bInTwoSided,
		TFunctionRef<const FVector&(int32)> InGetPosition, FVoxelAssetPolygonHit& InOutHit) const;
};

struct WHFRAMEWORKEDITOR_API FVoxelAssetMeshResult
{
	TArray<FVoxelAssetMeshSection> Sections;
	FBox Bounds = FBox(ForceInit);
	int32 ExposedFaces = 0;
	int32 VertexCount = 0;
};

struct WHFRAMEWORKEDITOR_API FVoxelAssetSpatialPart
{
	FGuid Id;
	FTransform Transform;
	double CellSizeCm = 1.0;
	FBox Bounds = FBox(ForceInit);
	TSet<FIntVector> Occupied;
	TArray<FBox> CuboidBounds;
};

struct WHFRAMEWORKEDITOR_API FVoxelAssetSpatialIndex
{
	TArray<FVoxelAssetSpatialPart> Parts;
};

class WHFRAMEWORKEDITOR_API FVoxelAssetMesh
{
public:
	// OnlyPart 有效时输出该部件的轴心局部坐标；无效时输出根坐标系下的合并主体。
	static bool Build(const FVoxelAssetData& InData, FVoxelAssetMeshResult& OutMesh, FString& OutError,
		const TAtomic<bool>* InCancel = nullptr, FGuid InOnlyPart = FGuid(), bool bInIncludeSeparate = false,
		EVoxelAssetRenderMode InRenderMode = EVoxelAssetRenderMode::Pixel);
	static bool PartTransforms(const FVoxelAssetData& InData, TMap<FGuid, FTransform>& OutTransforms, FString& OutError);
	/** Generate pixel surfaces directly from non-overlapping part-local cuboids. */
	static bool BuildCuboids(const TArray<FVoxelAssetCuboid>& InVoxels, const TArray<FVoxelAssetPalette>& InPalette,
		const FTransform& InTransform, FVoxelAssetMeshResult& OutMesh, FString& OutError, const TAtomic<bool>* InCancel = nullptr,
		bool bInSmoothWeights = false);
	static FTransform PartPivotTransform(const FVoxelAssetPart& InPart, const FTransform& InPartTransform);
	static bool BuildIndex(const FVoxelAssetData& InData, FVoxelAssetSpatialIndex& OutIndex, FString& OutError);
	static bool Raycast(const FVoxelAssetSpatialIndex& InIndex, const FVector& InOrigin, const FVector& InDirection, FGuid& OutPart, FIntVector& OutCell, FIntVector& OutNormal);

private:
	static bool BuildSurface(const FVoxelAssetData& InData, const TMap<FGuid, FTransform>& Transforms, FVoxelAssetMeshResult& OutMesh,
		FString& OutError, const TAtomic<bool>* InCancel, FGuid InOnlyPart, bool bInIncludeSeparate,
		EVoxelAssetRenderMode InRenderMode);
};
