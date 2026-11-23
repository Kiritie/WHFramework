#include "Voxel/Voxels/Data/VoxelPlantData.h"
UVoxelPlantData::UVoxelPlantData()
{
    Shape = EVoxelShapeKind::Custom;
    RenderGroup = EVoxelRenderGroup::Foliage;
    bSolid = false;
    bOccludes = false;
    bReplaceable = true;
    bRequiresFloorSupport = true;
}
