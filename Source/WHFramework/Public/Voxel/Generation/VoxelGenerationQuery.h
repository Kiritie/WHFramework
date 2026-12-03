#pragma once

#include "CoreMinimal.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"

class FVoxelAquiferGenerator;
class FVoxelBiomeGenerator;
class FVoxelCaveGenerator;
struct FVoxelCaveCellSample;
class FVoxelClimateGenerator;
class FVoxelEcologyGenerator;
class FVoxelHydrologyGenerator;
using FVoxelHydrologyPlanner = FVoxelHydrologyGenerator;
class FVoxelSurfaceGenerator;
class FVoxelTerrainGenerator;
struct FVoxelTerrainHeightBatch;
enum class EVoxelEcologySourceKind : uint8;

#if WITH_DEV_AUTOMATION_TESTS
struct WHFRAMEWORK_API FVoxelGenerationPlanKeys
{
	TArray<FVoxelGenerationTileKey> Tiles;
	TArray<FVoxelEcologyTileKey> EcologyTiles;
};
#endif

struct WHFRAMEWORK_API FVoxelGenerationPlanKeyRanges
{
	FIntPoint TileMin;
	FIntPoint TileMax;
	FIntPoint EcologyMin;
	FIntPoint EcologyMax;
	int32 TileCount = 0;
	int32 EcologyCount = 0;
};

struct WHFRAMEWORK_API FVoxelGenerationStructureKeyRange
{
	FIntPoint Min;
	FIntPoint Max;
	int32 Count = 0;
};

class WHFRAMEWORK_API FVoxelGenerationQuery
{
public:
	FVoxelGenerationQuery();
	~FVoxelGenerationQuery();
	FVoxelGenerationQuery(const FVoxelGenerationQuery&) = delete;
	FVoxelGenerationQuery& operator=(const FVoxelGenerationQuery&) = delete;
	FVoxelGenerationQuery(FVoxelGenerationQuery&& InOther);
	FVoxelGenerationQuery& operator=(FVoxelGenerationQuery&& InOther);

	static constexpr int32 GenerationPlanTileSide = 256;
	static constexpr int32 EcologyTileSide = 64;

	// 只计算空间与数量，供原生容量接纳使用，不创建 Keys 正文。
	static bool GetPlanKeyRanges(const FVoxelGenerationBounds& InBounds,
		const FVoxelGenerationSettings& InSettings, FVoxelGenerationPlanKeyRanges& OutRanges, FString& OutError);
	static bool GetStructureKeyRange(
		const FVoxelGenerationBounds& InBounds,
		FVoxelGenerationStructureKeyRange& OutRange,
		FString& OutError);

#if WITH_DEV_AUTOMATION_TESTS
	// 兼容无账本夹具；生产按范围迭代，不返回无租约数组。
	static FVoxelGenerationPlanKeys GatherPlanKeys(
		const FVoxelGenerationBounds& InBounds,
		const FVoxelGenerationSettings& InSettings);

	static void GatherStructureTiles(
		const FVoxelGenerationBounds& InBounds,
		TArray<FVoxelGenerationTileKey>& OutTiles);
#endif

	static FVoxelHydrologyRegionKey HydrologyKeyForVoxel(
		int32 InX,
		int32 InY,
		const FVoxelGenerationSettings& InSettings, uint32 InAlgorithmVersion);

	static int64 HydrologyKeySide(const FVoxelGenerationSettings& InSettings, uint32 InAlgorithmVersion);
	static FVoxelHydrologyRegionKey HydrologyTopologyKeyForVoxel(
		int32 InX, int32 InY, const FVoxelGenerationSettings& InSettings);
	// 上下文由调用者事先授予，Query 只延长原强引用，不创建回调 heap 或控制器。
	void SetMissingHydrologyObserver(
		TSharedPtr<void, ESPMode::ThreadSafe> InContext,
		void (*InObserver)(void*, const FVoxelHydrologyRegionKey&))
	{
		MissingHydrologyContext = MoveTemp(InContext);
		MissingHydrologyObserver = InObserver;
	}

	bool EnsureHydrologyPlan(
		const FVoxelHydrologyRegionKey& InKey,
		FVoxelHydrologyPlanPtr& OutPlan,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr, bool bInScheduleHydrologyDependencies = false) const;

	bool AdvanceHydrologyComponent(const FVoxelHydrologyRegionKey& InKey, EVoxelHydrologyChannelDetail InDetail,
		FString& OutError, const TAtomic<bool>* InCancel) const;
	bool AdvanceScheduledHydrologyRegion(const FVoxelHydrologyRegionKey& InKey, EVoxelGenerationPlanKind InKind,
		FString& OutError, const TAtomic<bool>* InCancel) const;
	bool CrossesRiverPath(const FIntPoint& From, const FIntPoint& To, bool& OutCrosses, FString& OutError) const;
	bool SampleRoutePlanningColumn(int32 InX, int32 InY, FVoxelColumnSample& OutColumn, FString& OutError) const;
	bool EnsureHydrologyTopology(const FVoxelHydrologyRegionKey& InKey,
		FVoxelHydrologyPlanPtr& OutPlan, FString& OutError, const TAtomic<bool>* InCancel) const;

	bool EnsureCavePlan(
		const FVoxelGenerationTileKey& InKey,
		FVoxelCavePlanPtr& OutPlan,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	bool EnsureStructurePlan(
		const FVoxelGenerationTileKey& InKey,
		FVoxelStructurePlanPtr& OutPlan,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	bool EnsureFeaturePlan(
		const FVoxelGenerationTileKey& InKey,
		FVoxelFeaturePlanPtr& OutPlan,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	bool EnsureEcologyPlan(
		const FVoxelEcologyTileKey& InKey,
		FVoxelEcologyPlanPtr& OutPlan,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	// 生产绑定原事实账本与显式或原 TLS 消费者；失败不替换 OutQuery。
	static bool Create(
		TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
		TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> InCache,
		FVoxelGenerationQuery& OutQuery,
		FString& OutError,
		bool bInUseColumnCache = true,
		bool bInRequireReadyHydrology = false,
		bool bInRequireReadyPlans = false,
		const FVoxelGenerationConsumerKey* InConsumer = nullptr,
		const FVoxelTerrainResourceLease* InRequiredOutputLease = nullptr);

	bool PrepareColumns(
		const FVoxelGenerationBounds& InBounds,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr);
	bool PrepareEnvironmentColumnRead(
		int32 InX,
		int32 InY,
		FString& OutError);

	bool Prepare(
		const FVoxelGenerationBounds& InBounds,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr);

	bool PrepareStructuresOnly(
		const FVoxelGenerationBounds& InBounds,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr);

	bool SampleEnvironmentColumn(
		int32 InX,
		int32 InY,
		FVoxelColumnSample& OutColumn,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	bool ResolveSurfaceCandidate(
		int32 InX,
		int32 InY,
		FVoxelSurfaceCandidate& OutCandidate,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	/** A rejected base column never requests hydrology or enters the natural-column cache. */
	bool SampleFilteredEnvironmentColumn(int32 InX, int32 InY,
		TFunctionRef<bool(const FVoxelColumnSample&)> InAcceptBase, bool& OutAccepted,
		FVoxelColumnSample& OutColumn, FString& OutError, const TAtomic<bool>* InCancel = nullptr) const;

	/** Read terrain and climate before published water and surface materials are applied. */
	bool GetBaseColumn(int32 InX, int32 InY, FVoxelColumnSample& OutColumn, FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	/** Finish an existing base column with published hydrology. A miss leaves the column untouched and schedules no work. */
	bool TryFinishPublishedEnvironmentColumn(int32 InX, int32 InY, FVoxelColumnSample& InOutBase,
		bool& bOutReady, FString& OutError) const;

	struct FPublishedHydrologyWindow
	{
		void VisitRequiredSources(FVoxelGenerationRequiredSourceScope::FVisit Visit) const;
	private:
		friend class FVoxelGenerationQuery;
		static constexpr int32 MaxSide = 4;
		TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> ConfigIdentity;
		TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> CacheIdentity;
		FVoxelGenerationConsumerKey Consumer;
		uint64 Generation = 0;
		FIntPoint Min = FIntPoint::ZeroValue;
		FIntPoint Max = FIntPoint::ZeroValue;
		FIntPoint First = FIntPoint::ZeroValue;
		int32 Width = 0;
		FVoxelHydrologyPlanPtr Plans[MaxSide * MaxSide];
		const FVoxelHydrologyPlan* WaterAt(int32 X, int32 Y, const FVoxelGenerationRecipe& Recipe) const;
	};
	// Inclusive bounds. A missing tile is an optional read and leaves observed dependencies unchanged.
	bool TryCapturePublishedHydrologyWindow(const FIntPoint& Min, const FIntPoint& Max, FPublishedHydrologyWindow& Out,
		bool& bReady, FString& Error) const;
	bool IsPublishedHydrologyWindowCurrent(const FPublishedHydrologyWindow& Window) const;
	FVoxelTerrainHeightBatch MakeTerrainHeightBatch() const;
	// Each lane writes its own output. The owner checks the window generation after joining the lanes.
	bool SamplePublishedEnvironmentColumn(int32 X, int32 Y, const FPublishedHydrologyWindow& Window,
		FVoxelColumnSample& Out, FVoxelTerrainHeightBatch* InHeights = nullptr) const;
	// Returns the ground height, slope and surface water fields consumed by placement and road grading.
	bool SamplePublishedGroundColumns(TConstArrayView<FIntPoint> Cells, TArrayView<FVoxelColumnSample> Out,
		bool& bReady, FString& Error) const;

	bool SampleColumn(
		int32 InX,
		int32 InY,
		FVoxelColumnSample& OutColumn,
		FString& OutError) const;

	bool SampleSymbol(
		const FIntVector& InPosition,
		uint32& OutValue,
		FString& OutError) const;

	/** Check whether a prepared natural cell still belongs to an ecology owner after all generation stages.
	 *  Saved and runtime edits must be checked separately by the caller. */
	bool SampleEcologyOwnership(const FIntVector& InPosition, const FVoxelStableId& InOwner,
		uint32& OutValue, bool& bOutOwned, FString& OutError) const;
	/** Resolve the surviving natural ecology owner without enumerating candidate trees. */
	bool SampleEcologyOwner(const FIntVector& InPosition, uint32& OutValue,
		FVoxelStableId& OutOwner, FString& OutError, EVoxelEcologySourceKind* OutSourceKind = nullptr) const;

	// 输出由调用者持有；失败可能已写入前缀，调用者应在整体成功后发布。
	bool SampleColumnSymbols(
		const FIntPoint& InColumn,
		int32 InMinZ,
		TArrayView<uint32> OutValues,
		FString& OutError,
		const FVoxelColumnSample* InNaturalColumn = nullptr) const;
	uint64 GetHydrologyGeneration() const { return CacheGeneration; }

#if WITH_DEV_AUTOMATION_TESTS
	// 仅兼容无账本夹具；绑定账本的 Query 必须使用调用者 span。
	bool SampleColumnSymbols(const FIntPoint& InColumn, int32 InMinZ, int32 InCount,
		TArray<uint32>& OutValues, FString& OutError) const;
#endif

	TConstArrayView<FVoxelStructurePlanPtr>
		GetPreparedStructurePlans() const;
	uint64 GetRequiredInputBytes() const;
	int32 GetRequiredInputLeaseCount() const;
	// 原读者强持的 lease/native immutable 来源，不转移所有权、不分配枚举 backing。
	void VisitRequiredSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit, bool bInIncludeCallerOutput = true) const;

private:
	bool AdvanceHydrologyRegion(const FVoxelHydrologyRegionKey& InKey, TOptional<EVoxelHydrologyChannelDetail> InDetail,
		bool bInScheduleGraphs, FString& OutError, const TAtomic<bool>* InCancel) const;

	struct FPreparedState
	{
		FPreparedState();
		~FPreparedState();
		FPreparedState(const FPreparedState&) = delete;
		FPreparedState& operator=(const FPreparedState&) = delete;
		FPreparedState(FPreparedState&& InOther);
		FPreparedState& operator=(FPreparedState&& InOther);

		void Reset();
		bool Reserve(
			const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
			const FVoxelGenerationConsumerKey& InConsumer,
			int32 InTileCount,
			int32 InEcologyCount,
			bool bInStructuresOnly,
		uint64 InExistingInputBytes,
		int32 InRequiredLeaseCount,
			FString& OutError);

		// 数组先释放真实 backing，再销毁覆盖它们的原 Input 租约。
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> HydrologyRetention;
		TArray<FVoxelCavePlanPtr> Caves;
		TArray<FVoxelEcologyPlanPtr> Ecology;
		TArray<FVoxelFeaturePlanPtr> Features;
		TArray<FVoxelStructurePlanPtr> Structures;
		TArray<EVoxelGenerationStage, TFixedAllocator<uint8(EVoxelGenerationStage::TopLayer) + 1>> ActiveStages;
		FVoxelGenerationBounds Bounds;
		const TAtomic<bool>* Cancel = nullptr;
		bool bColumnsPrepared = false;
		bool bSymbolsPrepared = false;
	};

	bool ValidateConsumer(FString& OutError) const;
	bool RetainHydrologyReads(
		const FVoxelGenerationBounds& InBounds,
		int64 InMargin,
		TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>& OutRetention,
		FString& OutError) const;

	bool SamplePlanColumn(
		const FIntVector& InPosition,
		FVoxelColumnSample& OutColumn,
		const TAtomic<bool>* InCancel) const;

	bool SamplePlanSymbol(
		const FIntVector& InPosition,
		uint32& OutSymbol,
		const TAtomic<bool>* InCancel) const;

	bool ResolveSymbol(const FIntVector& InPosition, const FVoxelColumnSample& InColumn,
		uint32& OutValue, FString& OutError) const;

	bool ComputeBaseColumn(
		int32 InX,
		int32 InY,
		FVoxelColumnSample& OutColumn, FVoxelTerrainHeightBatch* InHeights = nullptr) const;

	bool ComputeNaturalColumn(
		int32 InX,
		int32 InY,
		FVoxelColumnSample& OutColumn,
		FString& OutError,
		const TAtomic<bool>* InCancel) const;

	bool FinishNaturalColumn(int32 InX, int32 InY, FVoxelColumnSample& InOutColumn,
		FString& OutError, const TAtomic<bool>* InCancel, const FVoxelHydrologyPlan* InPublishedWater = nullptr) const;

	bool ApplyHydrology(
		int32 InX,
		int32 InY,
		FVoxelColumnSample& InOutColumn,
		FString& OutError,
		const TAtomic<bool>* InCancel) const;


	bool IsInsidePreparedXY(
		int32 InX,
		int32 InY) const;

	bool ApplyStage(
		EVoxelGenerationStage InStage,
		const FIntVector& InPosition,
		const FVoxelColumnSample& InColumn,
		const FVoxelCaveCellSample& InCave,
		uint32& InOutValue,
		FString& OutError,
		bool* OutNaturalDecoration = nullptr) const;

private:
	TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config;
	TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> Cache;
	uint64 CacheGeneration = 0;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	// 同步调用者强持输出，Query 只冻结已授额下限，不接管其寿命。
	uint64 RequiredOutputInputBytes = 0;
	int32 RequiredOutputLeaseCount = 0;
	FVoxelGenerationRequiredSource RequiredOutputSource;
	FVoxelGenerationSamplers Samplers;
	FPreparedState Prepared;
	const FPreparedState* Preparing = nullptr;
	bool bUseColumnCache = true;
	bool bRequireReadyHydrology = false;
	bool bRequireReadyPlans = false;
	// 保留协议前缀，内部采样诊断最多 1023 TCHAR；外部 FString 输出仍归调用者。
	mutable TCHAR PlanSampleError[1024] = {};
	TSharedPtr<void, ESPMode::ThreadSafe> MissingHydrologyContext;
	void (*MissingHydrologyObserver)(void*, const FVoxelHydrologyRegionKey&) = nullptr;
};
