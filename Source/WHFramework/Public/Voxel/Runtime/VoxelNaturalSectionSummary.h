#pragma once

#include "Voxel/Runtime/VoxelBlockState.h"

struct FVoxelRuntimeDefinition;
class FVoxelShapeRegistry;

// 已完成项目生成覆盖的自然基底。只保留分类和六个面的遮挡证明，不持有体素或存档改动。
struct WHFRAMEWORK_API FVoxelNaturalSectionSummary
{
	uint64 GeneratorIdentity = 0;
	uint64 RegistryRevision = 0;
	uint64 ShapeRevision = 0;
	uint32 FluidLayers = 0;
	bool bAllAir = true;
	bool bAllOpaqueSolid = true;
	uint8 OpaqueSolidFaces = 0x3f;

	bool Matches(uint64 InGenerator, uint64 InRegistry, uint64 InShapes) const;
	void IncludeRun(int32 InFirst, int32 InLast, bool bAir, bool bOpaqueSolid, bool bFluid = false);
	static bool IsOpaqueSolid(const FVoxelRuntimeDefinition* InDefinition, const FVoxelShapeRegistry& InShapes, uint16 InState);
};
