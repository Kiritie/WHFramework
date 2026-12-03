#include "Voxel/Runtime/VoxelNaturalSectionSummary.h"

#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Runtime/VoxelRuntimeDefinition.h"

bool FVoxelNaturalSectionSummary::Matches(const uint64 InGenerator, const uint64 InRegistry, const uint64 InShapes) const
{
	return GeneratorIdentity != 0 && GeneratorIdentity == InGenerator && RegistryRevision == InRegistry && ShapeRevision == InShapes;
}

bool FVoxelNaturalSectionSummary::IsOpaqueSolid(const FVoxelRuntimeDefinition* InDefinition,
	const FVoxelShapeRegistry& InShapes, const uint16 InState)
{
	if (!InDefinition || !InDefinition->bSolid || !InDefinition->bOccludes || InDefinition->EntityKind ||
		InDefinition->Shape != EVoxelShapeKind::FullCube || InDefinition->RenderGroup != EVoxelRenderGroup::Opaque) return false;
	const auto* Shape = InDefinition->FindShape(InShapes, InState);
	return Shape && (Shape->OcclusionMask & 0x3f) == 0x3f;
}

void FVoxelNaturalSectionSummary::IncludeRun(const int32 InFirst, const int32 InLast, const bool bAir, const bool bOpaqueSolid, const bool bFluid)
{
	check(InFirst >= 0 && InFirst <= InLast && InLast < VoxelBlock::Volume);
	static_assert(VoxelBlock::Size == 32);
	if (bFluid)
	{
		const int32 FirstLayer = InFirst / VoxelBlock::FaceArea;
		const int32 LastLayer = InLast / VoxelBlock::FaceArea;
		FluidLayers |= (MAX_uint32 << FirstLayer) & (MAX_uint32 >> (31 - LastLayer));
	}
	bAllAir &= bAir;
	if (bOpaqueSolid) return;
	bAllOpaqueSolid = false;
	if (!OpaqueSolidFaces) return;
	// X 紧密排列。跨行的连续段一定同时经过两侧 X 面，跨层同理经过两侧 Y 面。
	const int32 FirstRow = InFirst / VoxelBlock::Size;
	const int32 LastRow = InLast / VoxelBlock::Size;
	const int32 FirstZ = FirstRow / VoxelBlock::Size;
	const int32 LastZ = LastRow / VoxelBlock::Size;
	if (FirstRow != LastRow || InLast % VoxelBlock::Size == VoxelBlock::Size - 1) OpaqueSolidFaces &= ~(1 << 0);
	if (FirstRow != LastRow || InFirst % VoxelBlock::Size == 0) OpaqueSolidFaces &= ~(1 << 1);
	if (FirstZ != LastZ || LastRow % VoxelBlock::Size == VoxelBlock::Size - 1) OpaqueSolidFaces &= ~(1 << 2);
	if (FirstZ != LastZ || FirstRow % VoxelBlock::Size == 0) OpaqueSolidFaces &= ~(1 << 3);
	if (LastZ == VoxelBlock::Size - 1) OpaqueSolidFaces &= ~(1 << 4);
	if (FirstZ == 0) OpaqueSolidFaces &= ~(1 << 5);
}
