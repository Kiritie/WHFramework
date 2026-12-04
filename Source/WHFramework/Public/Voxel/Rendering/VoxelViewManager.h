#pragma once

#include "CoreMinimal.h"
#include "Voxel/Rendering/VoxelViewSourceId.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Geometry/VoxelSectionMesher.h"
#include "Voxel/Rendering/VoxelCoverage.h"
#include "Voxel/Rendering/VoxelCoverageIndex.h"
#include "Voxel/Rendering/VoxelPublishBudget.h"
#include "Voxel/Rendering/VoxelFinePage.h"
#include "Voxel/Rendering/VoxelPublishGroups.h"
#include "Voxel/Rendering/VoxelSurfaceProxy.h"
#include "Voxel/Streaming/VoxelInterest.h"
#include "Voxel/Rendering/VoxelFineBuildState.h"
#include "Voxel/Runtime/VoxelChangeHierarchy.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"

class FVoxelTaskScheduler;
class FVoxelGenerationPipeline;
class FVoxelGenerationCacheRetentionLease;
struct FVoxelGenerationBounds;
struct FVoxelGenerationDependencyStatus;
struct FVoxelOverlayPreflightStatus;
class FVoxelViewPublisher;
class UVoxelMeshComponent;
class UVoxelModule;
class UWorld;

struct FVoxelMacroTileData;
struct FVoxelCoverageBox;
struct FVoxelCoverageRect;
struct FVoxelRepresentationInvalidate;
struct FVoxelRepresentationReply;
struct FVoxelRemoteCoarseInput;
struct FVoxelSectionMeshResult;
struct FVoxelSectionSnapshot;
struct FVoxelSectionStamp;
struct FVoxelTaskResult;
struct FVoxelInterestDelta;
struct FVoxelWaterSurfaceTileData;
struct FVoxelAffectedRepresentationKeys;
struct FVoxelFineShardGeometry;
struct FVoxelFineShardEvidence;
struct FVoxelFineOwnerEvidence;
struct FVoxelTerrainRenderAtom;
class IVoxelTerrainPresentedSnapshot;

struct WHFRAMEWORK_API FVoxelTerrainGeometryMetrics
{
	FVoxelTerrainGeometry Geometry;
	uint64 Vertices = 0;
	uint64 Triangles = 0;
	uint64 MeshBytes = 0;
	double BuildMilliseconds = 0.0;
	bool bGenerated = false;
	bool bPresented = false;
};

struct WHFRAMEWORK_API FVoxelTerrainWorkMetrics
{
	uint64 Completed = 0;
	uint64 Failed = 0;
	uint64 Canceled = 0;
	uint64 Stale = 0;
	uint64 Retried = 0;
	double BuildMilliseconds = 0.0;
};

struct WHFRAMEWORK_API FVoxelTerrainTargetReadiness
{
	FVoxelTerrainGeometry Geometry;
	FName DataAdmissionGate;
	FName PresentationGate;
	FVoxelTerrainSpatialKey PresentationDependency;
	FName PresentationDependencyGate;
	uint64 MeshVertices = 0;
	uint64 MeshTriangles = 0;
	uint64 MeshBytes = 0;
	bool bMeshMetricsAvailable = false;
	uint64 NativeTriangles = 0;
	uint64 RetainedCoarseTriangles = 0;
	bool bNativeGeometryReady = false;
	bool bNativeKnownEmpty = false;
	bool bDataReady = false;
	bool bMeshReady = false;
	bool bPresented = false;
	bool bVisible = false;
	bool bKnownEmpty = false;
	bool bFailed = false;
	bool bDirty = false;
	bool bPublishing = false;
	bool bPresentationHidden = false;
	int32 RequiredSections = 0;
	int32 ReadySections = 0;
	int32 PresentedSections = 0;
};

struct WHFRAMEWORK_API FVoxelTerrainReadinessSnapshot
{
	uint64 WorldEpoch = 0;
	uint64 PublicationRevision = 0;
	uint64 FineLayoutRevision = 0;
	int32 FineUniqueTargetAtoms = 0;
	int32 FineUniqueNativeClassifiedAtoms = 0;
	int32 FineUniqueNativeNonemptyAtoms = 0;
	bool bAdoptingInputs = false;
	bool bInitialLayout = false;
	TMap<FGuid, FVoxelStreamingSource> Sources;
	TArray<FVoxelTerrainTargetReadiness> Targets;
};

struct WHFRAMEWORK_API FVoxelPrimaryFineReadiness
{
	int32 Required = 0;
	int32 Ready = 0;
	int32 Renderable = 0;
	int32 Presented = 0;
	int32 Owned = 0;
	int32 Hidden = 0;
	int32 PublicationPending = 0;
	bool bFailed = false;

	bool IsComplete() const
	{
		return Required > 0 && Ready >= Required && Presented >= Required;
	}
};

class WHFRAMEWORK_API FVoxelViewManager
{
public:
	FVoxelViewManager(
		UVoxelModule& InModule,
		FVoxelTaskScheduler& InScheduler,
		uint64 InWorldEpoch);

	~FVoxelViewManager();

	void Tick(
		uint64 InInterestRevision,
		TConstArrayView<FVector> InObservers);
	void RefreshTaskPriorities();
	void AdvanceInterestInputs(uint64 InRevision, TConstArrayView<FVector> InObservers);
	void ApplyInterestDelta(const FVoxelInterestDelta& InDelta);
	FVoxelFrameTimings GetFrameTimings() const { return FrameTimings; }
	EVoxelTerrainResourceAdmission GetLastServiceResourceAdmission() const { return LastServiceResourceAdmission; }
	FVoxelGenerationConsumerKey GetServiceControlConsumer() const
	{
		return FVoxelGenerationConsumerKey::Section(WorldEpoch, TaskOwnerId, TaskOwnerIncarnation, {}, 1);
	}
	const TMap<FVoxelTerrainSpatialKey, FVoxelTerrainGeometryMetrics>& GetGeometryMetrics() const
	{
		return GeometryMetrics;
	}
	FVoxelTerrainWorkMetrics GetTerrainWorkMetrics() const;
	void LogTerrainGeometryMetrics() const;
	bool OnTask(FVoxelTaskResult&& InResult);
	void InvalidateSection(const FIntVector& InKey);
	void InvalidateNeighbors(const FIntVector& InKey);
	void OnContentChanged(const FIntVector& InSection);
	void OnOwnershipChanged(const FVoxelFineShardKey& InKey);
	void OnCollisionChanged(const FIntVector& InSection);
	void OnPresentationReady(const FVoxelFineShardKey& InKey);
	void OnGenerationDependencyReady(const FVoxelGenerationConsumerKey& InConsumer);

	bool ApplyRemoteRepresentation(
		const FVoxelRepresentationReply& InReply,
		const FVoxelTerrainGeometry& InExpected,
		FString& OutError);

	bool InvalidateRemoteRepresentations(const FVoxelRepresentationInvalidate& InInvalidate,
		int32& InOutCursor, FString& OutError, int32 InMaximumEntries = 8);

	void Reset();
	bool TryResetForWorldStop(FString& OutError);
	bool HasPrimaryRepresentation() const;
	FVoxelRepresentationReadiness GetRepresentationReadiness() const;
	FVoxelTerrainReadinessSnapshot CaptureTerrainReadiness() const;
#if !UE_BUILD_SHIPPING
	bool TryCountPublishedTerrainMeshes(int32& OutCount, uint64& OutSerial, uint64& OutScratchBytes,
		double& OutMilliseconds, FString& OutError) const;
#endif
	TSharedPtr<const IVoxelTerrainPresentedSnapshot, ESPMode::ThreadSafe> CapturePresentedSnapshot() const;
	bool IsFinePresented(const FIntVector& InSection) const;
	bool IsLatestFinePresented(const FIntVector& InSection) const;
	bool TrySamplePresentedFluid(const FIntVector& InCell, bool& bOutFluid) const;
	bool IsFineGeometryPrepared(const FIntVector& InSection) const;
	bool IsFinePresentationCurrent(const FVoxelFineOwnerEvidence& InEvidence) const;
	TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> FindFineCollisionGeometry(
		const FIntVector& InSection, bool& bOutExpected) const;
	bool IsTerrainGeometryPresented(const FVoxelTerrainGeometry& InGeometry) const;
	bool RequiresSectionData(const FIntVector& InKey) const;
	FVoxelPrimaryFineReadiness GetPrimaryFineReadiness(
		const TMap<FIntVector, FVoxelExactDemand>& InExact) const;
	FVoxelPrimaryFineReadiness GetFineRadiusReadiness(
		TConstArrayView<FIntVector> InFineKeys) const;
#if WITH_DEV_AUTOMATION_TESTS
	static TMap<int32, uint8> ResolveAdmissionLanes(
		TConstArrayView<FVoxelViewAdmission> InAdmissions,
		TFunctionRef<bool(const FVoxelViewAdmission&)> InIsReady);
	static int32 ResolveActiveAdmissionKind(
		TConstArrayView<FVoxelViewAdmission> InAdmissions,
		TFunctionRef<bool(const FVoxelViewAdmission&)> InIsReady,
		int32* OutPriority = nullptr);
#endif

private:
	struct FInterestInputRoot
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
		bool bInitialLayout = false;
		TSet<FIntVector> FineWanted;
		TSet<FVoxelSurfaceTileKey> SurfaceWanted;
		TSet<FVoxelMacroTileKey> MacroWanted;
		FVoxelFinePagePlan FinePagePlan;
		TArray<FBox> InitialFineExclusions;
		TMap<FVoxelTerrainSpatialKey, TArray<FBox>> InitialCoarseExclusions;
	};
	struct FInterestWorkspace
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
		TSharedPtr<FInterestInputRoot, ESPMode::ThreadSafe> Root;
		TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> Snapshot;
		TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> PreviousSnapshot;
		TArray<FVoxelPublishGroupKey> ChangedCoverage;
		TArray<FVoxelPublishGroupKey> Retirements;
		TArray<FVoxelFinePageKey> LayoutChanges;
		TArray<int32> ChangedGeometry;
		TArray<FVoxelFineShardKey> RetiredShards;
		TArray<FVoxelFineShardKey> ChangedShardOwners;
		TAtomic<bool> bPreparationComplete{false};
		TAtomic<bool> bPreparationCanceled{false};
		int32 Phase = 0;
		int32 Cursor = 0;
		bool bWaitingHierarchyCapacity = false;
		uint64 HierarchyCapacityVersion = 0;
		EVoxelTerrainResourceAdmission HierarchyAdmission = EVoxelTerrainResourceAdmission::Granted;
	};
	struct FInterestPreparationTask
	{
		TSharedPtr<FInterestWorkspace, ESPMode::ThreadSafe> Workspace;
		int32 AddedCapacity = 0;
		int32 RemovedCapacity = 0;
		int32 ShardCapacity = 0;
		bool bInitialLayout = false;
		void operator()() const;
	};
	FInterestInputRoot EmptyInputRoot;
	TSharedPtr<FInterestInputRoot, ESPMode::ThreadSafe> AppliedInputRoot;
	TSharedPtr<FInterestInputRoot, ESPMode::ThreadSafe> CoverageInputRoot;
	bool bCoverageReadScope = false;
	// 高位标记真实覆盖状态，低位标记临时覆盖读Scope；不会被无关资源事件更新。
	uint64 CoverageCommitGateRevision = 0;
	TSharedPtr<FInterestInputRoot, ESPMode::ThreadSafe> RetirementInputRoot;
	bool bRetirementReadScope = false;
	FInterestInputRoot& GetInputRoot();
	const FInterestInputRoot& GetInputRoot() const;
	TSharedPtr<FInterestWorkspace, ESPMode::ThreadSafe> InterestWorkspace;
	TSharedPtr<FInterestWorkspace, ESPMode::ThreadSafe> CommittedWorkspaceEvents;
	void ReleaseInputRoot(TSharedPtr<FInterestInputRoot, ESPMode::ThreadSafe>& InRoot);
	void ReleaseInterestWorkspace(TSharedPtr<FInterestWorkspace, ESPMode::ThreadSafe>& InWorkspace);
	bool BeginInterestWorkspace(TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> InSnapshot);
	void AdvanceInterestWorkspace(double InDeadline);
	bool TryCommitInterestRoot();
	void CancelInterestWorkspace();
	void AdvanceCommittedInterestEvents(double InDeadline);
	struct FFineShardWorker;
	struct FF0FineWorker;
	friend class FVoxelFineAdmissionRetentionTest;
	friend class FVoxelFinePresentationCapacityTest;
	struct FFineShardSlot
	{
		FVoxelFineBuildState Build;
		FVoxelGenerationBounds ExternalModelOwners;
		uint64 ExternalModelWindowSignature = 0;
		uint64 ExternalModelInterestRevision = 0;
		uint64 RejectedNaturalProofMeshRevision = 0;
		TSharedPtr<const void, ESPMode::ThreadSafe> RegistrationLease;
		FVoxelGenerationConsumerKey Consumer;
		FVoxelTaskStamp SubmittedStamp;
		TOptional<FVoxelFineOverlayCapture> PendingCapture;
		TSharedPtr<FFineShardWorker, ESPMode::ThreadSafe> PendingWorker;
		TSharedPtr<FF0FineWorker, ESPMode::ThreadSafe> PendingF0Worker;
		TOptional<FVoxelTaskRequest> PendingRequest;
		TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> AdmissionResources;
		FVoxelGenerationConsumerKey AdmissionConsumer;
		uint64 AdmissionCapacityVersion = 0;
		bool bWaitingAdmissionCapacity = false;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> SamplesReadyLease;
		TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> SamplesReady;
		TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> RenderGeometry;
		TSharedPtr<const FVoxelFineShardEvidence, ESPMode::ThreadSafe> RenderEvidence;
		// 发布分片最大 64 cells，按实际区段边长为每个成员预留引用和事务号。
		static constexpr int32 MaximumAtomsPerAxis = 64 / VoxelBlock::Size;
		static constexpr int32 MaximumAtoms = MaximumAtomsPerAxis * MaximumAtomsPerAxis * MaximumAtomsPerAxis;
		static_assert(MaximumAtoms > 0 && MaximumAtoms <= 64 && 64 % VoxelBlock::Size == 0);
		TArray<TSharedPtr<FVoxelTerrainRenderAtom, ESPMode::ThreadSafe>, TInlineAllocator<MaximumAtoms>> RenderAtoms;
		FGuid RenderTransactions[MaximumAtoms] = {};
		EVoxelTerrainResourceAdmission RenderAdmission = EVoxelTerrainResourceAdmission::Granted;
		uint64 RenderCapacityVersion = 0;
		bool bWaitingRenderBootstrap = false;
		int32 RenderPieceCursor = 0;
		int32 RenderBatchCursor = 0;
		int32 RenderTriangleCursor = 0;
		int32 RenderInstanceCursor = 0;
		int32 RenderLeaseCursor = -2;
		int32 RenderAtomCursor = 0;
		uint64 CollisionWaitMask = 0;
		uint64 CollisionWaitDemandRevision = 0;
		bool bRenderPrepared = false;
		bool bPresentationComplete = false;
		bool bCycleNeedsPresentation = false;
		enum class EBatchPublication : uint8
		{
			Eligible,
			Queued,
			Batched,
			RetryIndividually
		};
		EBatchPublication BatchPublication = EBatchPublication::Eligible;
		double PresentationQueuedAt = 0.0;
		int32 PresentationQueueIndex = INDEX_NONE;
		uint8 PresentationQueueBand = 0;
		double FirstQueuedSeconds = 0.0;
		uint64 QueueSequence = 0;
		bool bSubmitted = false;
		bool bDependencyWake = true;
		int32 AdmissionQueueIndex = INDEX_NONE;
		uint8 AdmissionQueueBand = 0;
		uint64 LastAdmissionScan = 0;
		int32 OrderIndex = INDEX_NONE;
	};
	void RefreshExternalModelWindows(const FVoxelFineShardKey& InKey, FFineShardSlot& InOutSlot);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> FineShardBackingLease;
	int32 FineShardBackingCapacity = 0;
	int32 FineShardBackingRejectedCount = 0;
	uint64 FineShardBackingReleaseVersion = 0;
	EVoxelTerrainResourceAdmission FineShardBackingAdmission = EVoxelTerrainResourceAdmission::Granted;
	TMap<FVoxelFineShardKey, FFineShardSlot> FineShardSlots;
	int64 FineShardOwnershipAtomCapacity = 0;
	TSparseArray<FVoxelFineShardKey> FineShardSlotOrder;
	int32 NativeFineRetirementCursor = 0;
	TSparseArray<FVoxelFineShardKey> FinePresentationQueues[static_cast<uint8>(EVoxelTerrainServiceBand::Count)];
	int32 FinePresentationQueueCursors[static_cast<uint8>(EVoxelTerrainServiceBand::Count)] = {};
	FGuid FineShardOwnerId = FGuid::NewGuid();
	uint64 NextFineShardIncarnation = 0;
	uint64 NextFineShardSequence = 0;
	struct FFineShardAdmissionLane
	{
		static constexpr int32 MaximumPending = 32;
		TOptional<FVoxelFineShardKey> LastScanned;
		int32 ScanCursor = 0;
		int32 Remaining = 0;
		int32 PendingCursor = 0;
		TArray<FVoxelFineShardKey, TFixedAllocator<MaximumPending>> Pending;
	};
	TWeakPtr<const FVoxelTerrainPublicationInputs, ESPMode::ThreadSafe> FineShardAdmissionInputs;
	FFineShardAdmissionLane CriticalFineShardAdmissions;
	FFineShardAdmissionLane BackgroundFineShardAdmissions;
	struct FFineShardWorkQueue
	{
		TArray<int32> Slots;
		int32 Cursor = 0;
	};
	// 0 为等待外部容量释放的槽，其余队列按真实服务带分组；每个槽至多占一个位置。
	FFineShardWorkQueue FineShardWorkQueues[int32(EVoxelTerrainServiceBand::Count)];
	int32 FineShardReadyCount = 0;
	int32 NextFineAdmissionBand = 1;
	int32 FineMovementAdmissionCursor = 0;
	uint64 FineShardScanSerial = 0;
	uint64 FineShardAdmissionScans = 0;
	uint64 FineShardAdmissionAttempts = 0;
	uint64 FineAirProofAccepted = 0;
	uint64 FineEnclosedProofAccepted = 0;
	uint64 FineShardReadyAttempts = 0;
	int32 FineShardPresentationCursor = 0;
	int32 ConsecutiveFineMovementPreparations = 0;
	FVoxelTerrainWorkSelection FineShardAdmissionSelection;
	FVoxelTerrainWorkSelection FineShardPresentationSelection;
	double FineShardAdmissionCostMicroseconds = 50.0;
	double FineShardPresentationCostMicroseconds = 25.0;
	void ProcessFineShardAdmissions(double InDeadline);
	void SetFineShardWorkQueue(FFineShardSlot& InSlot, int32 InBand);
	void RefreshFineShardWorkQueue(const FVoxelFineShardKey& InKey);
	void WakeFineShardNaturalProofs(const FIntVector& InSection);
	bool IsFineShardWantedByAnyWindow(const FVoxelFineShardKey& InKey, bool bRenderOnly = false) const;
	struct FFinePresentationBatch
	{
		TArray<TSharedPtr<const FVoxelTerrainRenderAtom, ESPMode::ThreadSafe>, TFixedAllocator<8>> Atoms;
		FVoxelTerrainServicePriority Priority;
		double FirstQueued = 0.0;
		bool bRequiresCollision = false;
	};
	struct FFinePresentationBatches
	{
		FFinePresentationBatch Lanes[int32(EVoxelTerrainServiceBand::Count)][2];
	};
	bool PrepareFineShardPresentations(double InDeadline = MAX_dbl, FFinePresentationBatches* InBatches = nullptr);
	void FlushFinePresentations(FFinePresentationBatch& InBatch);
	bool IsFinePresentationInputCurrent(const FIntVector& InSection, const FVoxelFineOwnerEvidence& InEvidence) const;
	const FVoxelTerrainServicePriority* FindFineShardServicePriority(const FVoxelFineShardKey& InKey) const;
	void EnqueueFinePresentation(const FVoxelFineShardKey& InKey);
	void ReleasePresentedFineGeometry(const FVoxelFineShardKey& InKey, FFineShardSlot& InSlot);
	void OnFineOwnershipChanged(const FIntVector& InSection);
	void OnPresentationReady(const FIntVector& InSection);
	void AdvanceNativeFineRetirement(double InDeadline);
	void RefreshTerrainStatistics();
	FVoxelTerrainMetricEvidence SampleTerrainMetric(const FVoxelTerrainMetricEvidence::FTarget& InTarget) const;
	int32 StatisticsInputPhase = 0;
	int32 StatisticsInputCursor = 0;
	int32 StatisticsEvidenceCursor = 0;
	uint64 StatisticsInputRevision = 0;
	bool IsFineReadinessTerminalFailure(const FIntVector& InSection, bool bInGeometryPrepared, bool bInPresented) const;
	bool RequestFineShard(const FVoxelFineShardKey& InKey, double InDeadlineSeconds);
	bool RequestF0Fine(const FIntVector& InSection, uint64 InRevision);
	bool ReserveFineShardSlots(int32 InCount, FString& OutError, bool bExactCapacity = false);
	bool EnsureFineShardRegistration(const FVoxelFineShardKey& InKey);
	static void ClearFineShardAdmission(FFineShardSlot& InSlot);
	static bool IsFineShardAdmissionWaiting(FFineShardSlot& InSlot);
	static void WaitFineShardAdmission(FFineShardSlot& InSlot,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources, uint64 InVersion,
		const FVoxelGenerationConsumerKey* InCapacityOwner = nullptr);
	bool RejectFineShardAdmission(const FVoxelFineShardKey& InKey, const FVoxelFineBuildAttempt& InAttempt,
		const FString& InError, uint64 InCapacityVersion);
	bool SubmitFineShardAdmission(const FVoxelFineShardKey& InKey, const FVoxelFineBuildAttempt& InAttempt);
	void CancelFineShardAdmission(const FVoxelFineShardKey& InKey);
	void ApplyF0FineShardResult(const FVoxelFineShardKey& InKey, uint64 InRevision,
		const FVoxelSectionStamp& InSectionStamp, const FVoxelFineBuildAttempt& InAttempt,
		const FVoxelGenerationConsumerKey& InConsumer, FVoxelTaskResult&& InResult);
	void ApplyFineShardResult(const FVoxelFineShardKey& InKey, const FVoxelFineBuildAttempt& InAttempt,
		const FVoxelGenerationConsumerKey& InConsumer, FVoxelTaskResult&& InResult);
	void RetireFineShard(const FVoxelFineShardKey& InKey);
	struct FCoveragePassSnapshot
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
		bool bComplete = false;
		TSet<FIntVector> PresentedFineSections;
		TMap<FIntVector, FVoxelFinePageKey> PresentedFineOwners;
		TArray<FVoxelCoverageBox> Fine;
		TArray<FVoxelCoverageRect> Surface;
		TArray<FVoxelCoverageRect> Macro;
		TArray<FVoxelCoverageRect> Heightfield;
		TArray<FVoxelCoverageRect> WantedHeightfield;
	};
	FVoxelCoverageIndex CoverageIndex;
	FVoxelCoverageIndex HeightfieldCoverageIndex;
	TMap<FVoxelTerrainSpatialKey, uint64> CoverageIndexRetries;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CoverageIndexRetryLease;
	int32 CoverageIndexRetryCapacity = 0;
	int32 CoverageIndexRetryCursor = 0;
	void BindCoverageIndexResources();
	bool ReserveCoverageIndexRetries(int32 InCount);
	bool ApplyCoverageIndexRecord(const FVoxelCoverageRecord& InRecord);
	void AdvanceCoverageIndexRecovery(double InDeadline);
	void IndexCoverage(const FVoxelViewKey& InKey);
	void IndexCoverage(const FVoxelSurfaceTileKey& InKey);
	void IndexCoverage(const FVoxelMacroTileKey& InKey);
	void RefreshIndexedCoverage(const FVoxelCoverageRect& InBounds);
	void CaptureCoverageCandidates(TSet<FIntVector>& OutFine, TSet<FVoxelSurfaceTileKey>& OutSurface, TSet<FVoxelMacroTileKey>& OutMacro) const;
	mutable uint64 CoverageIndexNodesVisited = 0;
	mutable uint64 CoverageRecordsExamined = 0;
	mutable uint64 CoverageRecordsCaptured = 0;
	mutable uint64 CoverageReadGuards = 0;
	void BuildCoveragePassSnapshot(FCoveragePassSnapshot& OutSnapshot) const;
	FVoxelCoverageRect TerrainCoverageRect(const FVoxelViewKey& InKey) const;
	void GatherFinePageCandidates(const TSet<FVoxelViewKey>& InCandidates, TSet<FVoxelFinePageKey>& OutPages) const;
	bool IsFineReplacementReady(const FIntVector& InKey, const FCoveragePassSnapshot& InSnapshot) const;
	bool IsSurfaceReplacementReady(const FVoxelSurfaceTileKey& InKey, const FCoveragePassSnapshot& InSnapshot) const;
	bool IsMacroReplacementReady(const FVoxelMacroTileKey& InKey, const FCoveragePassSnapshot& InSnapshot) const;
#if WITH_DEV_AUTOMATION_TESTS
	friend class FVoxelFineShardAttemptIsolationTest;
	friend class FVoxelCriticalDependencyAdmissionTest;
	friend class FVoxelFinePageObsoleteDirtyCleanupTest;
	friend class FVoxelManagerLocalCoverageTest;
	friend class FVoxelVolumePlanInputReuseTest;
	friend class FVoxelCoverageDrainProgressTest;
	friend class FVoxelInterestInputBudgetTest;

	friend class FVoxelFinePageCoverageTest;
	friend class FVoxelKnownEmptyPageIntegrationTest;
	friend class FVoxelDeferredRepresentationAdmissionTest;
#endif
	void UpdateWantedTimestamps(double InNow);
	bool IsCriticalDependency(const FVoxelViewAdmission& InAdmission) const;
	bool IsCriticalDependency(const FVoxelTerrainSpatialKey& InKey) const;
	void ProcessAdmissions(double InDeadline);
	void ProcessDataAdmissions(double InDeadline);
	void ProcessServiceAdmissions(bool bInDataOnly, double InDeadline);
	bool ReserveServiceAdmissionAges(int32 InStage, int32 InCount);
	void PruneServiceAdmissionAges(int32 InStage, double InDeadline);
	bool IsServiceAdmissionIdentityCurrent(const FVoxelTaskKey& InIdentity) const;
	void RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission InAdmission);
	void EnumerateServiceResourceSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const;
	bool IsAdmissionDataReady(const FVoxelViewAdmission& InAdmission, bool bIncludePending = false) const;
	bool IsAdmissionMeshReady(const FVoxelViewAdmission& InAdmission) const;
	bool IsAdmissionPresented(const FVoxelViewAdmission& InAdmission) const;
	void RefreshTerrainBuildStage();
	bool IsFineCoverageReady(const FIntVector& InSection, const IVoxelTerrainPresentedSnapshot* InPresented) const;
	void RebuildFinePagePlan();
	void MarkFinePageDirty(const FVoxelFinePageKey& InPage);
	void InvalidateFinePageLayout(const FVoxelFinePageKey& InPage);
	void RetireFinePageLayoutState(const FVoxelFinePageKey& InPage);
	FString LastFinePagePlanningError;
	void InvalidateFinePresentation(const FIntVector& InSection);
	void InvalidateRepresentationKeys(const FVoxelAffectedRepresentationKeys& InAffected);
	bool IsPreparedDataCurrent(const FVoxelTaskKey& InKey) const;
	FVoxelTaskStamp MakeRepresentationStamp(const FVoxelTerrainGeometry& InGeometry, uint64 InRevision) const;
	void RecordDataAdmissionGate(const FVoxelTaskStamp& InStamp, FName InGate);
	bool IsRepresentationStampCurrent(const FVoxelTaskStamp& InStamp) const;
	bool HasDeferredRepresentation(const FVoxelTaskStamp& InStamp) const;
	void PrunePreparedData();
	bool CheckCoarsePreflight(const FVoxelGenerationDependencyStatus& InStatus, const FVoxelTaskRequest& InRequest, const TCHAR* InStage);
	bool CheckCoarsePreflight(const FVoxelOverlayPreflightStatus& InStatus, const FVoxelTaskRequest& InRequest, const TCHAR* InStage);
	bool CheckCoarsePreflight(bool bInReady, bool bInFailed, const FString& InError, const FVoxelTaskRequest& InRequest, const TCHAR* InStage);
	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> RetainPreparedEnvironment(
		const FVoxelTaskKey& InKey, const FVoxelGenerationPipeline& InGenerator,
		const FVoxelGenerationBounds& InBounds);
	bool EnqueuePreparedData(FVoxelTaskRequest&& InRequest, uint64 InCompletionBytes = 0);
	void RemovePreparedData(const FVoxelTaskKey& InKey);
	bool TryAcceptPreparedRevision(const FVoxelTaskKey& InKey, FVoxelTaskResult& InOutResult);
	TSharedPtr<const FVoxelTaskResult, ESPMode::ThreadSafe> FindPreparedData(const FVoxelTaskKey& InKey);
	void RebuildAdmissions(TConstArrayView<FVector> InObservers);
	void UpdateTaskPriorities();
	bool ResolveTaskServicePriority(EVoxelTaskKind InKind, const FVoxelTaskStamp& InStamp,
		EVoxelWorkClass& InOutWorkClass, FVoxelTerrainServicePriority& OutPriority) const;
	int32 AdmissionTerrainStage(const FVoxelViewAdmission& InAdmission) const;

	bool CommitTerrainOwnership(const FVoxelPublishGroupKey& InKey, TConstArrayView<FVoxelViewKey> InTarget);
	double MinimumObserverDistanceCells(const FVector& InWorldCenter) const;
	double MinimumObserverDistanceCells(const FVoxelGenerationBounds& InCellBounds) const;
	bool IsAdmissionTerminalFailure(const FVoxelViewAdmission& InAdmission) const;
	bool TrySubmitAdmission(const FVoxelViewAdmission& InAdmission);
	void CancelStaleViewTasks();
	bool UsesClippedCoarsePages() const;
	TArray<FIntRect> GetRequestedCoarseColumns(const FVoxelTerrainSpatialKey& InKey) const;
	void RefreshCoarseFootprint(const FVoxelTerrainSpatialKey& InKey);
	FVector SurfaceWorldCenter(const FVoxelSurfaceTileKey& InKey) const;
	FVector MacroWorldCenter(const FVoxelMacroTileKey& InKey) const;

	void ApplyTaskServicePriority(FVoxelTaskRequest& InRequest) const;
	bool CanEnqueueViewTask(const FVoxelTaskRequest& InRequest);
	bool EnqueueViewTask(FVoxelTaskRequest&& InRequest);
	void RecordTerrainMesh(const FVoxelTerrainSpatialKey& InKey, const FVoxelSectionMeshResult& InMesh, double InBuildMilliseconds);
	void LogRepresentationState(TConstArrayView<FVector> InObservers);
	void MarkCoverageDirty();
	void MarkCoverageDirty(const FVoxelCoverageRect& InBounds);
	static void MergeCoverageRect(TArray<FVoxelCoverageRect>& InOutRects, const FVoxelCoverageRect& InBounds);
	void InvalidateCoverageCommitGate();
	void ExpandActiveCoverage(const FVoxelCoverageRect& InBounds);
	void RetryActiveCoverage();
	FVoxelCoverageRect PublishGroupCoverageRect(const FVoxelPublishGroupKey& InKey) const;
	void MarkPublishGroupCoverageDirty(const FVoxelPublishGroupKey& InKey);
	void MarkPublishGroupCoverageDirty(const FGuid& InGroup);
	FGuid BeginPublishGroup(const FVoxelPublishGroupKey& InKey);
	void RestorePublicationGroups();
	bool CoverageAffects(const FVoxelCoverageRect& InBounds) const;
	bool ShouldDeferCoverage(const FVoxelCoverageRect& InBounds) const;
	bool ShouldDeferCoverage(const FVoxelTaskStamp& InStamp) const;
	FVoxelCoverageRect CoverageBounds(const FVoxelTaskStamp& InStamp) const;
	void InvalidateRepresentationKey(const FVoxelTerrainSpatialKey& InKey);
	struct FPublicationLayout
	{
		double PlanningStartedSeconds = 0.0;
		FCoveragePassSnapshot CoverageSnapshot;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CandidateLease;
		TSet<FVoxelViewKey> TerrainSourceCandidates;
		TSet<FVoxelViewKey> TargetTerrainNodes;
		TSet<FVoxelViewKey> PreviousTerrainNodes;
		TSet<FIntVector> LocalFineKeys;
		TSet<FVoxelSurfaceTileKey> LocalSurfaceKeys;
		TSet<FVoxelMacroTileKey> LocalMacroKeys;
	};
	struct FPublicationSources
	{
		TArray<FVoxelCoverageRect> RecheckCoverageRects;
	};
	bool NeedsInitialPublication(const FVoxelPublishGroupKey& InKey, FVoxelViewSourceId InSource, bool bInVisible) const;
	FVoxelGameThreadContinuation PublishInitialSourcesSteps(FPublicationLayout& InLayout, FPublicationSources& InSources);
	FVoxelGameThreadContinuation PublishDynamicSourcesSteps(FPublicationLayout& InLayout, FPublicationSources& InSources);
	FVoxelGameThreadContinuation GatherPresentedCoarseSpansSteps(const IVoxelTerrainPresentedSnapshot& Snapshot,
		const FVoxelCoverageRect& Rect, TArray<FBox>& Spans) const;
	FVoxelGameThreadContinuation UpdatePublicationCoverageSteps(const FGuid& InGroup, FVoxelViewSourceId InSource,
		TArray<FBox> InBoxes, TSharedPtr<const TArray<FBox>, ESPMode::ThreadSafe> InCommon = nullptr, bool bInRetainPresented = false);
	void ResolveCoverageVisibility();
	FVoxelGameThreadContinuation ResolveInitialLayoutSteps();

	FVoxelGameThreadContinuation PublishTerrainLayoutSteps(FPublicationLayout InLayout);
	FVoxelGameThreadContinuation ResolveCoverageVisibilitySteps();
	FVoxelGameThreadContinuation RecheckPublishedCoverageSteps(uint64 InIncarnation, TArray<FVoxelCoverageRect> InRecheck);
	FVoxelGameThreadContinuation CaptureCoverageCandidateSteps(
		TSet<FIntVector>& OutFine, TSet<FVoxelSurfaceTileKey>& OutSurface, TSet<FVoxelMacroTileKey>& OutMacro,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutLease, bool& OutComplete) const;
	FVoxelGameThreadContinuation AcquireCoverageCapacitySteps(uint64 InBytes,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InOutLease, bool& OutComplete) const;
	FVoxelGameThreadContinuation BuildCoverageSnapshotSteps(FCoveragePassSnapshot& OutSnapshot) const;
	void CleanupRetiredRepresentations(double InNow);
	FVoxelGameThreadContinuation CleanupRetiredRepresentationSteps(double InNow, FVoxelPublishGroupKey InCandidate);
	bool ReleaseRetirementGeometry(const FVoxelTerrainSpatialKey& InKey);
	bool IsRetirementWanted(const FVoxelPublishGroupKey& InCandidate, bool bInAppliedOnly = false) const;
	void ResetRetirementContinuation();
	void QueueRetirement(const FVoxelPublishGroupKey& InKey);
	void RemoveRetirement(const FVoxelPublishGroupKey& InKey);

	FVoxelCoverageBox FineCoverageBox(const FIntVector& InKey) const;
	FVoxelCoverageRect FineCoverageRect(const FIntVector& InKey) const;
	FVoxelCoverageRect SurfaceCoverageRect(const FVoxelSurfaceTileKey& InKey) const;
	FVoxelCoverageRect MacroCoverageRect(const FVoxelMacroTileKey& InKey) const;
	void GatherReadyWantedFineBoxes(TArray<FVoxelCoverageBox>& OutCoverage) const;
	void GatherReadyWantedSurfaceRects(TArray<FVoxelCoverageRect>& OutCoverage) const;
	void GatherReadyWantedMacroRects(TArray<FVoxelCoverageRect>& OutCoverage) const;
	void GatherCurrentRenderDomainRects(TArray<FVoxelCoverageRect>& OutCoverage) const;
	bool IsFineReplacementReady(const FIntVector& InKey) const;
	bool IsSurfaceReplacementReady(const FVoxelSurfaceTileKey& InKey) const;
	bool IsMacroReplacementReady(const FVoxelMacroTileKey& InKey) const;
	bool IsFineInsideRenderDomain(const FIntVector& InKey) const;
	bool IsSurfaceInsideRenderDomain(const FVoxelSurfaceTileKey& InKey) const;
	bool IsMacroInsideRenderDomain(const FVoxelMacroTileKey& InKey) const;
	static bool HasRenderableMesh(const FVoxelSectionMeshResult& InMesh);
	bool TryResolveFineWithoutMesh(const FIntVector& InSection, uint64 InRevision);


	bool RequestFine(const FIntVector& InSection, uint64 InRevision);
	bool RequestSurface(const FVoxelSurfaceTileKey& InKey, int32 InPriority, bool bDataOnly = false);
	bool RequestMacro(const FVoxelMacroTileKey& InKey, int32 InPriority, bool bDataOnly = false);

	bool PublishFine(const FVoxelTaskResult& InResult);
	bool PublishSurface(const FVoxelTaskResult& InResult);
	void PublishWater(const FVoxelTaskResult& InResult);
	bool PublishMacro(const FVoxelTaskResult& InResult);

private:
	static constexpr double RetireDelaySeconds = 0.20;
	static constexpr double OutsideDomainRetireDelaySeconds = 0.50;

	UVoxelModule& Module;
	FVoxelTaskScheduler& Scheduler;
	uint64 WorldEpoch = 0;
	TWeakObjectPtr<UWorld> OriginalWorld;
	bool bStopRequested = false;
	bool bStopInProgress = false;
	bool bStopPrepared = false;
	bool bStopComplete = false;
	FGuid TaskOwnerId = FGuid::NewGuid();
	uint64 TaskOwnerIncarnation = 1;
	mutable uint64 NextRepresentationAttempt = 0;
	struct FRepresentationAttempt
	{
		FVoxelTaskStamp Stamp;
		// Scheduler 交出结果后，覆盖回调消费前仍属于同一请求。
		EVoxelTaskKind DeferredKind = EVoxelTaskKind::None;
		FName DataAdmissionGate;
	};
	mutable TMap<FVoxelTerrainSpatialKey, FRepresentationAttempt> RepresentationAttempts;
	TMap<FVoxelTerrainSpatialKey, TSharedPtr<FVoxelRemoteCoarseInput, ESPMode::ThreadSafe>> RemoteCoarseInputs;
	TSharedPtr<const FVoxelRemoteCoarseInput, ESPMode::ThreadSafe> GetRemoteCoarseInput(
		const FVoxelTerrainGeometry& InGeometry, uint64 InRequiredRevision);
	uint64 AppliedInterestRevision = 0;
	bool bTerrainBuildStageDirty = true;
	bool bTaskPrioritiesDirty = false;
	TConstArrayView<FVoxelViewAdmission> Admissions;
	FVoxelPublishBudget& TerrainFrameBudget;
	bool bTerrainFrameBudgetActive = false;
	int32 NextManagerPhase = 0;
	int32 NextAdmissionPhase = 0;
	TSharedPtr<const FVoxelTerrainPublicationInputs, ESPMode::ThreadSafe> PendingPublicationInputs;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> PendingInterestSnapshot;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> QueuedInterestSnapshot;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> AppliedInterestSnapshot;
	bool bConsumingPublicationInputs = false;
	const FVoxelInterestSet& GetViewInterest() const;
	const FVoxelInterestSet& GetFineBuildInterest(const FVoxelFineShardKey& InKey) const;
	const FVoxelFineShardDemand* FindFineDemand(const FVoxelInterestSet& InInterest, const FVoxelFineShardKey& InKey) const;
	uint64 PendingInterestRevision = 0;
	int32 InterestInputPhase = 0;
	int32 InterestInputCursor = 0;
	bool bPendingPageLayoutChanged = false;
	FVoxelFinePagePlan PendingFinePagePlan;
	TSet<FVoxelFinePageKey> PendingLayoutInvalidations;
	double TerrainDeadline(double InMaximumMilliseconds) const;
	TArray<FVector> PriorityObservers;
	TMap<int32, int32> AdmissionScanIndices[4];
	TMap<int32, int32> DataScanIndices[4];
	TMap<int32, int32> DataFrontierScanIndices[4];
	struct FAdmissionServiceAge
	{
		double FirstQueuedSeconds = 0.0;
		uint64 Sequence = 0;
	};
	FVoxelTerrainWorkSelection AdmissionSelection[2];
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> AdmissionAgeLeases[2];
	TMap<FVoxelTaskKey, FAdmissionServiceAge> AdmissionAges[2];
	int32 AdmissionAgeCapacities[2] = {};
	int32 AdmissionAgeCleanupCursors[2] = {};
	bool bAdmissionAgeCapacityWaiting[2] = {};
	uint64 AdmissionAgeCapacityVersions[2] = {};
	bool bServiceSelectionCapacityWaiting[2] = {};
	uint64 ServiceSelectionCapacityVersions[2] = {};
	EVoxelTerrainResourceAdmission LastServiceResourceAdmission = EVoxelTerrainResourceAdmission::None;
	int32 ServiceAdmissionScans[2][4] = {};
	int32 ServiceAdmissionKinds[2] = {};
	double AdmissionCostEstimates[2][4] = {};
	uint64 NextAdmissionSequence = 0;
	TConstArrayView<int32> AdmissionPriorities;
	TMap<FVoxelTaskKey, TSharedPtr<FVoxelTaskResult, ESPMode::ThreadSafe>> PreparedData;
	TMap<FVoxelTaskKey, TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>> PreparedEnvironmentRetentions;
	uint64 PreparedDataBytes = 0;
	uint64 PendingDataBytes = 0;
	double AdmissionBandWidthCells = 64.0;
	double LastResolvedFrontier = 0.0;
	int32 LastActiveAdmissionKind = 4;
	int32 LastActiveAdmissionPriority = MAX_int32;
	int32 LastActiveDataKind = 4;
	int32 NextDataPriority = 0;
	int32 NextMeshPriority = 0;
	double ManagerPhaseEstimateMilliseconds[static_cast<uint8>(EVoxelPublishPhase::Count)] = {};
	double InterestMicrostepEstimateMilliseconds = 0.01;
	uint64 ManagerPhaseDeferrals[static_cast<uint8>(EVoxelPublishPhase::Count)] = {};
	double NextInterestProgressLog = 0.0;
	uint64 CommitGateQueriedFrames = 0;
	uint64 CommitGateClosedFrames = 0;
	uint64 CommitGateQueryCount = 0;
	uint64 CommitGateClosedQueryCount = 0;
	uint64 CommitGateQueryFrame = MAX_uint64;
	uint64 CommitGateClosedFrame = MAX_uint64;
	uint64 CommitGateConsecutiveClosedFrames = 0;
	uint64 CoveragePassFirstFrame = 0;
	uint64 CoveragePassFrameBuckets[4] = {};
	// 覆盖 pass 内单组发布失败的所有权矩形；pass 结束后转为局部脏区，不升级为全量重算。
	TArray<FVoxelCoverageRect> FailedPublishCoverageRects;
	double NextPlanTimingLog = 0.0;
	double NextPointHandoffLog = 0.0;
	double NextTimingLog = 0.0;
	void AdvanceCoveragePlan(double InDeadline);
	void AdvanceInitialLayout(double InDeadline);
	FVoxelGameThreadContinuation InitialLayoutContinuation;
	bool bInitialLayoutDirty = true;
	FVoxelGameThreadContinuation CoverageContinuation;
	bool bCoverageDrainPending = false;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> CoverageInterestSnapshot;
	FVoxelGameThreadContinuation RetirementContinuation;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> RetirementInterestSnapshot;
	FVoxelCoverageIndex RetirementCoverageRoot;
	FVoxelCoverageIndex RetirementHeightfieldRoot;
	FVoxelChangeHierarchySnapshot RetirementContentSnapshot;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> RetirementHierarchyResources;
	FVoxelGenerationConsumerKey RetirementHierarchyConsumer;
	EVoxelTerrainResourceAdmission RetirementHierarchyAdmission = EVoxelTerrainResourceAdmission::Granted;
	uint64 RetirementHierarchyCapacityVersion = 0;
	FIntVector RetirementContentMin;
	FIntVector RetirementContentMax;
	FVoxelCoverageRect RetirementBounds;
	FVoxelPublishGroupKey RetirementCandidate;
	TArray<FVoxelCoverageRect> RetirementScopeRects;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetirementScopeLease;
	TArray<FVoxelTaskResult> DeferredCoverageResults;
	int32 DeferredCoverageResultCursor = 0;
	struct FDeferredCoverageCallback
	{
		FVoxelCoverageRect Bounds;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
		TFunction<void()> Apply;
		FVoxelGameThreadContinuation Work;

		FDeferredCoverageCallback() = default;
		FDeferredCoverageCallback(const FVoxelCoverageRect& InBounds, TFunction<void()> InApply,
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InResourceLease = nullptr)
			: Bounds(InBounds), ResourceLease(MoveTemp(InResourceLease)), Apply(MoveTemp(InApply))
		{
		}
		FDeferredCoverageCallback(const FVoxelCoverageRect& InBounds, FVoxelGameThreadContinuation InWork)
			: Bounds(InBounds), Work(MoveTemp(InWork))
		{
		}
		FDeferredCoverageCallback(FDeferredCoverageCallback&& InOther)
			: Bounds(InOther.Bounds), ResourceLease(MoveTemp(InOther.ResourceLease)), Apply(MoveTemp(InOther.Apply)), Work(MoveTemp(InOther.Work))
		{
		}
		FDeferredCoverageCallback& operator=(FDeferredCoverageCallback&& InOther)
		{
			if (this != &InOther)
			{
				Work.Reset();
				Apply = nullptr;
				ResourceLease = MoveTemp(InOther.ResourceLease);
				Bounds = InOther.Bounds;
				Apply = MoveTemp(InOther.Apply);
				Work = MoveTemp(InOther.Work);
			}
			return *this;
		}
		FDeferredCoverageCallback(const FDeferredCoverageCallback&) = delete;
		FDeferredCoverageCallback& operator=(const FDeferredCoverageCallback&) = delete;
	};
	TQueue<FDeferredCoverageCallback> DeferredCoverageCallbacks;
	double NextBudgetLog = 0.0;
	mutable double NextIncompleteFineLog = 0.0;
	double CoverageStartedSeconds = 0.0;
	uint64 CoverageMicrosteps = 0;
	uint64 CoverageContentRevision = 0;
	bool bCoverageRetryRequested = false;
	bool bCoverageDirty = true;
	bool bCoverageDirtyFull = true;
	bool bActiveCoverageFull = true;
	TArray<FVoxelCoverageRect> DirtyCoverageRects;
	TArray<FVoxelCoverageRect> ActiveDirtyCoverageRects;
	TArray<FVoxelPublishGroupKey> RetirementQueue;
	TMap<FVoxelPublishGroupKey, int32> RetirementIndices;
	int32 RetirementCursor = 0;
	double NextRetireCheck = 0.0;
	double LastCoverageMilliseconds = 0.0;
	double LastRetireMilliseconds = 0.0;
	TMap<FVoxelTerrainSpatialKey, FVoxelTerrainGeometryMetrics> GeometryMetrics;
	TMap<FVoxelTerrainSpatialKey, FVoxelTerrainGeometryMetrics> PresentedGeometryMetrics;
	FVoxelTerrainWorkMetrics TerrainWorkMetrics;
	FVoxelFrameTimings FrameTimings;
	double NextRepresentationDebugLog = 0.0;
	int32 HeightfieldPublicationLogCursor = 0;
	TUniquePtr<FVoxelViewPublisher> Publisher;
	TMap<FVoxelPublishGroupKey, FGuid> OpenPublishGroups;
	TMap<FVoxelPublishGroupKey, FGuid> ActiveCoveragePublishGroups;

	TSet<FVoxelViewKey> VisibleTerrainNodes;
	TMap<FVoxelPublishGroupKey, TArray<FVoxelViewKey>> VisibleTerrainNodesByGroup;
	TSet<FIntVector> FineReady;
	TSet<FVoxelSurfaceTileKey> SurfaceReady;
	TSet<FVoxelMacroTileKey> MacroReady;

	TSet<FIntVector> FineSectionsWithRenderableMesh;
	TMap<FIntVector, FVoxelFinePageKey> PresentedFineSectionOwners;
	TSet<FVoxelFinePageKey> DirtyFinePages;
	TSet<FVoxelFinePageKey> PendingFinePages;
	bool bFinePresentationDirty = true;
	bool bHeightfieldTopologyDirty = true;
	uint64 FinePageLayoutRevision = 0;
	mutable uint64 CoverageSnapshotBuildCount = 0;
	uint64 TerrainCandidateCount = 0;
	uint64 FullTerrainActorScanCount = 0;
	TMap<FIntVector, uint64> FineRevisions;


	TMap<FVoxelSurfaceTileKey, FVoxelViewSourceId> SurfaceSources;
	TMap<FVoxelSurfaceTileKey, FVoxelViewSourceId> WaterSources;
	TMap<FVoxelMacroTileKey, FVoxelViewSourceId> MacroSources;
	TMap<FVoxelSurfaceTileKey, uint64> SurfaceRevisions;
	TMap<FVoxelMacroTileKey, uint64> MacroRevisions;

	TMap<FVoxelSurfaceTileKey, TSharedPtr<const FVoxelSurfaceTileData, ESPMode::ThreadSafe>> SurfaceData;
	TMap<FVoxelSurfaceTileKey, TSharedPtr<const FVoxelWaterSurfaceTileData, ESPMode::ThreadSafe>> WaterData;
	TMap<FVoxelMacroTileKey, TSharedPtr<const FVoxelMacroTileData, ESPMode::ThreadSafe>> MacroData;

	TMap<FIntVector, double> FineLastWanted;
	TMap<FVoxelSurfaceTileKey, double> SurfaceLastWanted;
	TMap<FVoxelMacroTileKey, double> MacroLastWanted;
};
