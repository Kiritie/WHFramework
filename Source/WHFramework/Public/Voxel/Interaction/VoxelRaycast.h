#pragma once
#include "CoreMinimal.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
enum class EVoxelTraceStatus:uint8{Hit,Miss,NeedsData,Invalid};
enum class EVoxelTraceGeometry : uint8
{
    Selection,
    Collision
};
struct WHFRAMEWORK_API FVoxelTraceResult
{
    EVoxelTraceStatus Status=EVoxelTraceStatus::Miss;
    FIntVector Index=FIntVector::ZeroValue,PlacementIndex=FIntVector::ZeroValue;
    FVector Point=FVector::ZeroVector,Normal=FVector::ZeroVector;
    double Distance=0;FVoxelBlockState State;bool bStartedInside=false;
};
class WHFRAMEWORK_API FVoxelRaycast
{
public:
    static FVoxelTraceResult Trace(const FVoxelWorldRuntime& World,const FVoxelRegistrySnapshot& Registry,
        const FVoxelShapeRegistry& Shapes,const FVector& Start,const FVector& Direction,double MaxDistance,double BlockSize,
        EVoxelTraceGeometry Geometry);
    static FVoxelTraceResult TraceWithBlockReader(const FVoxelRegistrySnapshot& Registry, const FVoxelShapeRegistry& Shapes,
        const FVector& Start, const FVector& Direction, double MaxDistance, double BlockSize, EVoxelTraceGeometry Geometry,
        TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> ReadBlock);
};
