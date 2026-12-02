#pragma once

class FVoxelTerrainResourceLease;
struct FVoxelHydrologyRiverComponent;

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Templates/Atomic.h"
#include "Templates/SharedPointer.h"
#include "Voxel/Generation/VoxelGenerationTypes.h"

struct FVoxelGenerationRecipe;
class FVoxelTerrainGenerator;
class FVoxelGenerationWorkspace;

struct WHFRAMEWORK_API FVoxelDrainageInput
{
    FIntPoint WorldMinCell = FIntPoint::ZeroValue;

    int32 Width = 0;
    int32 Height = 0;

    TArray<int32> GroundPlane;
    TArray<uint32> RainWeight;
    TArray<uint8> Allowed;

    /**
     * Cell index -> canonical receiving water plane.
     *
     * 只允许：
     * - Ocean Cell；
     * - Canonical Sink；
     * - 上层明确提供的跨域 Connector。
     *
     * Region 边缘不能自动当 Outlet。
     */
    TMap<uint32, int32> Outlets;
};

struct WHFRAMEWORK_API FVoxelDrainageResult
{
    TArray<int32> SpillPlane;
    TArray<int32> Parent;
    TArray<uint32> SettledOrder;
    TArray<uint64> Accumulation;
};

struct WHFRAMEWORK_API FVoxelBasinConnectorKey
{
    uint32 CellIndex = 0;
    uint8 Face = 0;

    bool operator==(const FVoxelBasinConnectorKey& InOther) const
    {
        return CellIndex == InOther.CellIndex &&
            Face == InOther.Face;
    }
};

FORCEINLINE uint32 GetTypeHash(const FVoxelBasinConnectorKey& InKey)
{
    return HashCombineFast(
        ::GetTypeHash(InKey.CellIndex),
        ::GetTypeHash(InKey.Face));
}

struct WHFRAMEWORK_API FVoxelBasinInput
{
    int32 Width = 0;
    int32 Height = 0;

    int32 WaterPlane = 0;

    TArray<int32> GroundPlane;
    TArray<uint8> Known;
    TArray<uint8> WaterMask;

    /**
     * 只有调用者已经验证过的外部水体连接，
     * 才能成为 Basin Connector。
     *
     * Plane 必须等于 WaterPlane。
     */
    TMap<FVoxelBasinConnectorKey, int32> ConnectorPlanes;
};

struct WHFRAMEWORK_API FVoxelBasinCertificate
{
    uint32 WaterCells = 0;
    uint32 ClosedEdges = 0;
    uint32 ConnectorEdges = 0;
};

struct WHFRAMEWORK_API FVoxelRiverShape
{
    int32 BedHalfWidth = 2;
    int32 WaterHalfWidth = 2;
    int32 BankWidth = 3;
    int32 ShoreWidth = 8;
    int32 Depth = 8;
    int32 MaxCutFill = 64;
    bool bWalkableMargins = false;
};

struct WHFRAMEWORK_API FVoxelRiverSection
{
    int32 BedPlane = 0;
    int32 WaterPlane = 0;
    int32 GroundPlane = 0;
    EVoxelRiverSurfaceZone Zone = EVoxelRiverSurfaceZone::None;
    bool bWet = false;
    bool bExceededCutFill = false;
};

namespace VoxelHydrology
{
    constexpr int32 CoverageSide = 64;
    WHFRAMEWORK_API bool BuildDrainage(
        const FVoxelDrainageInput& InInput,
        FVoxelDrainageResult& OutResult,
        FString& OutError,
        const TAtomic<bool>* InCancel = nullptr);

    WHFRAMEWORK_API bool TraceDrainage(
        const FVoxelDrainageInput& InInput,
        const FVoxelDrainageResult& InResult,
        uint32 InSource,
        int32 InRouteBudget,
        TArray<uint32>& OutPath,
        FString& OutError,
        FVoxelGenerationWorkspace* InOutputWorkspace = nullptr);

    WHFRAMEWORK_API bool ValidateBasin(
        const FVoxelBasinInput& InInput,
        FVoxelBasinCertificate& OutCertificate,
        FString& OutError,
        const TAtomic<bool>* InCancel = nullptr);

    WHFRAMEWORK_API bool EvaluateRiverSection(
        int32 InOriginalGround,
        int32 InWaterPlane,
        int32 InDistanceCells,
        const FVoxelRiverShape& InShape,
        FVoxelRiverSection& OutSection,
        FString& OutError);
}

struct WHFRAMEWORK_API FVoxelHydrologyGrid
{
    FIntPoint WorldMinCell = FIntPoint::ZeroValue;

    int32 Width = 0;
    int32 Height = 0;
    int32 CellSize = 1;

    TArray<int32> GroundPlane;
    TArray<uint32> RainWeight;
    TArray<uint8> Allowed;

    TMap<uint32, int32> OceanOutlets;
    TMap<uint32, int32> CanonicalSinkOutlets;

    bool IsValidIndex(uint32 InIndex) const;
    uint32 ToIndex(int32 InX, int32 InY) const;
    FIntPoint ToLocal(uint32 InIndex) const;
    FIntPoint ToWorldHydrologyCell(uint32 InIndex) const;
    bool TryToWorldVoxelXY(uint32 InIndex, FIntPoint& OutPoint) const;
};

struct WHFRAMEWORK_API FVoxelRiverSource
{
    FVoxelStableId Id;
    uint32 GridIndex = 0;
	uint32 ContinuationUpstreamIndex = MAX_uint32;
    uint64 Accumulation = 0;
    bool bContinuation = false;
};

struct WHFRAMEWORK_API FVoxelRiverRoutePoint
{
    FIntPoint Position = FIntPoint::ZeroValue;
    int32 WaterZ = 0;
    int32 BedHalfWidth = 1;
    int32 WaterHalfWidth = 1;
    int32 BankWidth = 3;
    int32 ShoreWidth = 8;
    int32 Depth = 0;
    uint64 Accumulation = 0;
};

struct WHFRAMEWORK_API FVoxelRiverShapePoint
{
    FIntPoint Position = FIntPoint::ZeroValue;
	bool bAnchor = false;
    int32 WaterZ = 0;
    int32 BedHalfWidth = 1;
    int32 WaterHalfWidth = 1;
    int32 BankWidth = 3;
    int32 ShoreWidth = 8;
    int32 Depth = 1;
    uint64 Accumulation = 0;
};

struct WHFRAMEWORK_API FVoxelRiverMeanderPoint
{
    FIntPoint Position = FIntPoint::ZeroValue;
	bool bAnchor = false;
    int32 WaterZ = 0;
    int32 BedHalfWidth = 1;
    int32 WaterHalfWidth = 1;
    int32 BankWidth = 3;
    int32 ShoreWidth = 8;
    int32 Depth = 1;
    uint64 Accumulation = 0;
    int32 MeanderOffset = 0;
    int32 Curvature = 0;
    bool bWalkableMargins = false;
    int8 LeftBankBias = 0;
    int8 RightBankBias = 0;
    int32 TerrainWaterCapZ = MAX_int32;

    int32 GetSurfaceWaterZ() const { return FMath::Min(WaterZ, TerrainWaterCapZ); }
};

struct WHFRAMEWORK_API FVoxelRiverRoute
{
    FVoxelStableId Id;
    FVoxelHydrologyRegionKey OwnerRegion;
    bool bContinuation = false;

    TArray<FVoxelRiverRoutePoint> Points;
    TArray<FVoxelRiverShapePoint> ShapePoints;
    TArray<FVoxelRiverMeanderPoint> MeanderPoints;

    FIntPoint Min = FIntPoint::ZeroValue;
    FIntPoint Max = FIntPoint::ZeroValue;
};

struct WHFRAMEWORK_API FVoxelLakePlan
{
    FVoxelStableId Id;
    FVoxelHydrologyRegionKey OwnerRegion;

    int32 WaterZ = MIN_int32;

    TArray<FIntPoint> Cells;

    FVoxelBasinCertificate Certificate;
};

struct WHFRAMEWORK_API FVoxelWaterfallSemantic
{
	FVoxelStableId Id;
	FIntVector Upstream = FIntVector::ZeroValue;
	FIntVector Downstream = FIntVector::ZeroValue;
	int32 HalfWidthCells = 1;
};

struct WHFRAMEWORK_API FVoxelRiverSegmentRef
{
    int32 RiverIndex = INDEX_NONE;
    int32 ShapePointIndex = INDEX_NONE;
};

struct WHFRAMEWORK_API FVoxelHydrologyInfluence
{
    int32 SurfaceWaterZ = MIN_int32;
    int32 GroundOverrideZ = MIN_int32;
	int32 RiverDistanceCells = MAX_int32;
	double RiverDistanceSquared = TNumericLimits<double>::Max();
	int32 BankDistanceCells = MAX_int32;
    int32 SignedWetEdgeDistanceCells = MAX_int32;
    int32 RiverWaterPlane = MIN_int32;
	int32 FloodplainStrengthQ15 = 0;
	FVoxelStableId RiverId;
	FVoxelStableId LakeId;
	EVoxelRiverSurfaceZone RiverZone = EVoxelRiverSurfaceZone::None;

    bool bRiver = false;
    bool bLake = false;
    bool bOcean = false;
    bool bCoast = false;
};

namespace VoxelHydrology
{
    WHFRAMEWORK_API void ApplyInfluenceToColumn(const FVoxelHydrologyInfluence& InInfluence,
        FVoxelColumnSample& InOutColumn);
}

struct WHFRAMEWORK_API FVoxelHydrologyPlan
{
	// 原正文 grant 的共享来源；深层 backing 先析构，controller deleter 仍保活到最后 weak。
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
    TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe> TopologyPlan;
    TArray<TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe>> TopologyPlans;
    TArray<TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe>> RiverComponents;
    bool bCompleteRiverIndex = false;
    bool bMacroAuthoritative = false;
    FVoxelHydrologyRegionKey Key;
    int32 RiverShapeSmoothingPasses = 1;
    int32 RiverSeed = 0;
    int32 RiverMeanderStrength = 8;
    int32 RiverMeanderFrequency = 96;
    int32 RiverMeanderOctaves = 2;
    int32 RiverMaxMeanderAngle = 35;

	// Voxel cell 单位的半开 core；Grid.WorldMinCell 则是 hydrology 格点单位。
	FIntPoint CoreMin =
		FIntPoint::ZeroValue;

	FIntPoint CoreMax =
		FIntPoint::ZeroValue;

    FVoxelHydrologyGrid Grid;
    FVoxelDrainageResult Drainage;

    TArray<FVoxelRiverRoute> Rivers;
    TArray<FVoxelLakePlan> Lakes;
	TArray<FVoxelWaterfallSemantic> Waterfalls;

	bool Finalize(FString& OutError, const TAtomic<bool>* InCancel = nullptr);
	bool IndexSelectedRiverCells(FString& OutError);
	bool HasSelectedRiverCell(const FIntPoint& InCell) const;
	void VisitHydrologyLeases(TFunctionRef<void(const FVoxelTerrainResourceLease*)> InVisit) const;
	void VisitHydrologyLeaseOwners(TFunctionRef<void(const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>&)> InVisit) const;
	bool BuildGeometry(FString& OutError, const TAtomic<bool>* InCancel = nullptr);
	bool BuildRiverGeometry(int32 InRiverIndex, FString& OutError, const TAtomic<bool>* InCancel = nullptr,
		const FIntPoint* InCurveControl = nullptr);
	bool BuildSpatialIndex(FString& OutError, const TAtomic<bool>* InCancel = nullptr);
	const FVoxelLakePlan* FindLakeAtOrigin(const FIntPoint& InOrigin) const;
	bool SampleBaseWater(int32 InWorldX, int32 InWorldY, int32 InOriginalGround, FVoxelHydrologyInfluence& OutInfluence) const;
	bool SampleRiverInfluence(int32 InWorldX, int32 InWorldY, int32 InOriginalGround, FVoxelHydrologyInfluence& OutInfluence) const;
#if WITH_DEV_AUTOMATION_TESTS
	void Finalize();
#endif
	bool ValidateRiverRoutes(FString& OutError) const;
    bool ValidateRiverRoutePoint(int32 RiverIndex, int32 PointIndex, FString& OutError) const;

    bool Sample(
        int32 InWorldX,
        int32 InWorldY,
        int32 InOriginalGround,
        FVoxelHydrologyInfluence& OutInfluence,
        const FVoxelHydrologyInfluence* InBaseWaterOverride = nullptr) const;

	/** 仅持有的 native heap backing；root、共享控制器与退休任务由 Cache 构建路径授予。 */
	uint64 GetAllocatedBytes() const;

private:
    friend class FVoxelHydrologyComponentBuild;
    friend class FVoxelTerrainWorkerComponent;
	TArray<uint8> SelectedRiverCells;
	TMap<
		FIntPoint,
		int32>
		LakeByCellOrigin;

	TMap<
		FIntPoint,
		TArray<FVoxelRiverSegmentRef>>
		RiverSegmentsByHydrologyCell;
};

class WHFRAMEWORK_API FVoxelHydrologyGenerator
{
public:
    using FFindHeightSource = TFunctionRef<bool(const FVoxelHydrologyRegionKey&,
        TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe>&)>;
    FVoxelHydrologyGenerator(
        TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe,
        TSharedRef<const FVoxelTerrainGenerator, ESPMode::ThreadSafe> InTerrain);

public:
    static bool DescribeTopology(const FVoxelHydrologyRegionKey& InKey, const FVoxelGenerationSettings& InSettings,
        FVoxelHydrologyGrid& OutGrid, FIntPoint& OutCoreMin, FIntPoint& OutCoreMax, FString& OutError);

    bool BuildTopology(
        const FVoxelHydrologyRegionKey& InKey,
        FVoxelHydrologyPlan& OutPlan,
        FString& OutError,
        const TAtomic<bool>* InCancel = nullptr, uint64 Epoch = 0, uint64 Generation = 0,
        const FFindHeightSource* InFindHeights = nullptr) const;

    bool BuildPlan(
        const FVoxelHydrologyRegionKey& InKey,
        FVoxelHydrologyPlan& OutPlan,
        FString& OutError,
        const TAtomic<bool>* InCancel = nullptr) const;

private:
    bool BuildHeightGrid(
        const FVoxelHydrologyRegionKey& InKey,
        FVoxelHydrologyGrid& OutGrid, FIntPoint& OutCoreMin, FIntPoint& OutCoreMax,
        FString& OutError,
        const TAtomic<bool>* InCancel, const FFindHeightSource* InFindHeights = nullptr) const;

    bool AddOceanOutlets(
        FVoxelHydrologyGrid& InOutGrid,
        FString& OutError) const;

    bool AddCanonicalSinkOutlets(
        FVoxelHydrologyGrid& InOutGrid,
        FString& OutError) const;

    bool SelectRiverSources(
        const FVoxelHydrologyGrid& InGrid,
        const FVoxelDrainageResult& InDrainage,
        const FVoxelHydrologyRegionKey& InOwnerRegion,
        TArray<FVoxelRiverSource>& OutSources,
        FString& OutError,
        FVoxelGenerationWorkspace& InOutputWorkspace) const;

    bool TraceRiver(
        const FVoxelHydrologyGrid& InGrid,
        const FVoxelDrainageInput& InInput,
        const FVoxelDrainageResult& InDrainage,
        const FVoxelHydrologyRegionKey& InOwnerRegion,
        const FVoxelRiverSource& InSource,
        TSet<uint32>& InOutClaimedDownstream,
        int32& InOutClaimedCapacity,
        FVoxelGenerationWorkspace& InWorkspace,
        FVoxelRiverRoute& OutRoute,
        FString& OutError) const;

    bool BuildLakes(
        const FVoxelHydrologyGrid& InGrid,
        TConstArrayView<int32> InParents,
        const FVoxelHydrologyRegionKey& InOwnerRegion,
        TArray<FVoxelLakePlan>& OutLakes,
        FString& OutError,
        const TAtomic<bool>* InCancel) const;

private:
    TSharedRef<
        const FVoxelGenerationRecipe,
        ESPMode::ThreadSafe> Recipe;

    TSharedRef<
        const FVoxelTerrainGenerator,
        ESPMode::ThreadSafe> Terrain;
};
