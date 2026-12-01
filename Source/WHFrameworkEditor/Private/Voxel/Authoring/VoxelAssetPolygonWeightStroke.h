#pragma once

#include "Voxel/Authoring/VoxelAssetMesh.h"

class FVoxelAssetPolygonBrush
{
public:
	FVoxelAssetPolygonBrush(const FVoxelAssetPolygonSurface& InSource, const FTransform& InPartTransform, double InRadiusCm);
	bool Paint(const FVoxelAssetPolygonHit& InHit, TFunctionRef<bool(int32, float)> InApply);

private:
	double RadiusCm;
	TArray<FVector> Positions;
	TArray<TArray<int32, TInlineAllocator<8>>> Neighbors;
	TMap<int32, float> StrongestSamples;
};

class FVoxelAssetPolygonWeightStroke
{
public:
	FVoxelAssetPolygonWeightStroke(const FVoxelAssetPolygonSurface& InSource, const FTransform& InPartTransform, const FGuid& InPart,
		const FGuid& InBone, TSet<FGuid> InLockedBones, double InRadiusCm, float InTargetWeight, float InStrength);
	bool Paint(const FVoxelAssetPolygonHit& InHit);
	const TMap<int32, TArray<FVoxelAssetWeight>>& GetWeights() const;
	void Apply(FVoxelAssetPolygonSurface& InOutSurface) const;

	const FGuid Part;
	const FGuid Bone;

private:
	const FVoxelAssetPolygonSurface& Source;
	const TSet<FGuid> LockedBones;
	float TargetWeight;
	float Strength;
	FVoxelAssetPolygonBrush Brush;
	TMap<int32, TArray<FVoxelAssetWeight>> Weights;
};

class FVoxelAssetPolygonColorStroke
{
public:
	FVoxelAssetPolygonColorStroke(const FVoxelAssetPolygonSurface& InSource, const FTransform& InPartTransform, const FGuid& InPart,
		double InRadiusCm, float InStrength, const FLinearColor& InColor);
	bool Paint(const FVoxelAssetPolygonHit& InHit);
	const TMap<int32, FColor>& GetColors() const;

	const FGuid Part;

private:
	const FVoxelAssetPolygonSurface& Source;
	float Strength;
	FLinearColor Color;
	FVoxelAssetPolygonBrush Brush;
	TMap<int32, FColor> Colors;
};
