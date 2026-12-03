#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

struct FVoxelAssetIsland
{
	FGuid Part;
	TArray<FIntVector> Cells;
	bool bLargest = false;
};

struct FVoxelAssetGeometryReport
{
	TArray<FVoxelAssetIsland> Islands;
	int64 Cells = 0;
	int64 Triangles = 0;
	int64 Vertices = 0;
	int32 Sections = 0;
	FString Summary;
};

class FVoxelAssetGeometryTools
{
public:
	static bool ValidateLOD(const FVoxelAssetLOD& InLOD, FString& OutError);
	static bool Analyze(const FVoxelAssetData& InData, FVoxelAssetGeometryReport& OutReport, FString& OutError, bool bInBuildMesh = true);
	// 处理指定网格，或在 ID 为空时处理所有未锁定网格；保留各网格的最大连通块。
	static bool StageIslandRemoval(const FVoxelAssetData& InData, const FGuid& InPart, int32 InMaximumCells, FVoxelAssetData& OutCandidate, int32& OutRemoved, FString& OutError);
};
