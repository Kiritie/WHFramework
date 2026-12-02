#pragma once

#include "CoreMinimal.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/VoxelGenerationConsumer.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Task/VoxelTerrainDependencyPriority.h"

enum class EVoxelPlanDependencyState : uint8
{
	Missing,
	Queued,
	Ready,
	Failed
};

struct WHFRAMEWORK_API FVoxelGenerationPlanDependency
{
	EVoxelGenerationPlanKind Kind = EVoxelGenerationPlanKind::Hydrology;
	FVoxelHydrologyRegionKey HydrologyKey;
	FVoxelGenerationTileKey TileKey;
	FVoxelEcologyTileKey EcologyKey;
	uint64 StableHash = 0;

	bool operator==(const FVoxelGenerationPlanDependency& InOther) const;
	FIntVector Coordinate() const;
};

FORCEINLINE uint32 GetTypeHash(const FVoxelGenerationPlanDependency& InDependency)
{
	return HashCombineFast(GetTypeHash(static_cast<uint8>(InDependency.Kind)),
		GetTypeHash(InDependency.Coordinate()));
}

// 捕获正文与原账本租约一起转交；拒收新捕获时保留调用方已接受的正文。
struct WHFRAMEWORK_API FVoxelGenerationPlanDependencyCapture
{
	FVoxelGenerationPlanDependencyCapture() = default;
	FVoxelGenerationPlanDependencyCapture(const FVoxelGenerationPlanDependencyCapture&) = delete;
	FVoxelGenerationPlanDependencyCapture& operator=(const FVoxelGenerationPlanDependencyCapture&) = delete;
	FVoxelGenerationPlanDependencyCapture(FVoxelGenerationPlanDependencyCapture&& InOther)
		: Lease(MoveTemp(InOther.Lease))
		, Values(MoveTemp(InOther.Values))
	{
	}
	FVoxelGenerationPlanDependencyCapture& operator=(FVoxelGenerationPlanDependencyCapture&& InOther)
	{
		if (this != &InOther)
		{
			// 先释放旧正文，再释放旧租约；新正文的授予仍由 InOther 持有。
			Values = MoveTemp(InOther.Values);
			Lease = MoveTemp(InOther.Lease);
		}
		return *this;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	TArray<FVoxelGenerationPlanDependency> Values;
};

struct WHFRAMEWORK_API FVoxelGenerationDependencyStatus
{
	bool bReady = false;
	bool bFailed = false;
	FString Error;
	bool bNeedsAdvance = false;
};

struct FVoxelGenerationBoundsPlanRanges
{
	FIntPoint TileMin, TileMax, EcologyMin, EcologyMax, WaterMin, WaterMax;
	bool operator==(const FVoxelGenerationBoundsPlanRanges&) const = default;
	friend uint32 GetTypeHash(const FVoxelGenerationBoundsPlanRanges& Ranges)
	{
		uint32 Hash = HashCombineFast(GetTypeHash(Ranges.TileMin), GetTypeHash(Ranges.TileMax));
		Hash = HashCombineFast(Hash, HashCombineFast(GetTypeHash(Ranges.EcologyMin), GetTypeHash(Ranges.EcologyMax)));
		return HashCombineFast(Hash, HashCombineFast(GetTypeHash(Ranges.WaterMin), GetTypeHash(Ranges.WaterMax)));
	}
};

struct FVoxelRetainedBoundsReadiness
{
	uint64 WorldEpoch = 0;
	uint64 CoordinatorIncarnation = 0;
	uint64 CacheGeneration = 0;
	uint64 AvailabilityRevision = 0;
	uint64 TopologyRevision = 0;
	uint64 CaptureSerial = 0;
	uint64 RetentionSerial = 0;
	uint64 SubscriptionRevision = 0;
	FGuid SubscriptionNode;
	bool bEligible = false;

	bool HasSamePlanVersions(const FVoxelRetainedBoundsReadiness& Other) const
	{
		return AvailabilityRevision && AvailabilityRevision == Other.AvailabilityRevision && WorldEpoch == Other.WorldEpoch &&
			CacheGeneration == Other.CacheGeneration && TopologyRevision == Other.TopologyRevision &&
			CoordinatorIncarnation == Other.CoordinatorIncarnation;
	}
	bool operator==(const FVoxelRetainedBoundsReadiness&) const = default;
	bool HasSameBinding(const FVoxelRetainedBoundsReadiness& Other) const
	{
		return bEligible && Other.bEligible && WorldEpoch == Other.WorldEpoch && CoordinatorIncarnation == Other.CoordinatorIncarnation &&
			CacheGeneration == Other.CacheGeneration && CaptureSerial == Other.CaptureSerial && RetentionSerial == Other.RetentionSerial &&
			SubscriptionNode == Other.SubscriptionNode && SubscriptionRevision == Other.SubscriptionRevision;
	}
};

class WHFRAMEWORK_API FVoxelGenerationPlanCoordinator
{
public:
	FVoxelGenerationPlanCoordinator(
		FVoxelTaskScheduler& InScheduler,
		TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
		TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> InCache,
		uint64 InWorldEpoch);
	~FVoxelGenerationPlanCoordinator();

	bool GatherForBounds(
		const FVoxelGenerationBounds& InBounds,
		const FVoxelGenerationConsumerKey& InConsumer,
		FVoxelGenerationPlanDependencyCapture& OutDependencies,
		FString& OutError, FVoxelGenerationBoundsPlanRanges* OutRanges = nullptr) const;
	bool GatherEnvironmentGeometry(const FVoxelGenerationBounds& InBounds, const FIntPoint& InOrigin,
		int32 InWidth, int32 InHeight, int32 InStep, bool bIncludeTreeCandidates,
		const FVoxelGenerationConsumerKey& InConsumer, FVoxelGenerationPlanDependencyCapture& OutDependencies,
		FString& OutError) const;

	bool GatherEnvironmentSamples(const FIntPoint& InOrigin, int32 InWidth, int32 InHeight, int32 InStep,
		const FVoxelGenerationConsumerKey& InConsumer, FVoxelGenerationPlanDependencyCapture& OutDependencies,
		FString& OutError) const;
	// 每个事实只等待自己的采样闭包，远处事实未完成不阻塞本地计划。
	bool GatherPrerequisites(const FVoxelGenerationPlanDependency& InDependency,
		FVoxelGenerationPlanDependencyCapture& OutDependencies, FString& OutError) const;

	bool RetainDependencies(
		TConstArrayView<FVoxelGenerationPlanDependency> InDependencies,
		const FIntPoint& InCenter, const FVoxelGenerationConsumerKey& InConsumer,
		TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>& OutRetention, FString& OutError) const;

	// Only for the same immutable environment geometry dependency capture already bound by Ensure.
	bool TryGetEnvironmentGeometryReadiness(const FVoxelGenerationConsumerKey& InConsumer,
		EVoxelWorkClass InWorkClass, const FVoxelTerrainServicePriority& InPriority,
		FVoxelGenerationDependencyStatus& OutStatus) const;

	FVoxelGenerationDependencyStatus Ensure(
		TConstArrayView<FVoxelGenerationPlanDependency> InDependencies,
		EVoxelWorkClass InWorkClass, const FVoxelTerrainServicePriority& InPriority,
		const FVoxelGenerationConsumerKey& InConsumer,
		const FVoxelGenerationCacheRetentionLease* InRetainedDependencies = nullptr,
		bool bInGatheredBoundsClosure = false);
	FVoxelGenerationDependencyStatus Ensure(
		TConstArrayView<FVoxelGenerationPlanDependency> InDependencies,
		EVoxelWorkClass InWorkClass,
		int32 InSourcePriority,
		double InDistanceScore,
		double InForwardScore,
		const FVoxelGenerationConsumerKey& InConsumer);

	FVoxelGenerationDependencyStatus EnsureEnvironment(const FIntPoint& InCell);
	FVoxelGenerationDependencyStatus EnsureEnvironmentBounds(const FVoxelGenerationBounds& InBounds,
		EVoxelWorkClass InWorkClass, int32 InSourcePriority, double InDistanceScore, double InForwardScore);
	void ReleaseConsumer(const FVoxelGenerationConsumerKey& InConsumer);
	void RetireEnvironmentConsumer(const FVoxelGenerationConsumerKey& InConsumer);
	void ReleaseEnvironment(const FIntPoint& InCell);
	uint64 GetWaitingConsumers(EVoxelGenerationPlanKind InKind) const;

	void SetConsumerWakeCallback(TFunction<void(const FVoxelGenerationConsumerKey&)> InCallback);
	int32 AdvanceConsumerWakes(double InDeadline, int32 InMaximumEdges);
	void Reset();

private:
	friend class FVoxelEmergeManager;
	FVoxelRetainedBoundsReadiness GetRetainedBoundsReadiness(const FVoxelGenerationConsumerKey& InConsumer,
		const FVoxelGenerationPlanDependencyCapture& InCapture, const FVoxelGenerationCacheRetentionLease* InRetention,
		EVoxelWorkClass InWorkClass, const FVoxelTerrainServicePriority& InPriority) const;
	bool HasVerifiedBounds(const FVoxelGenerationBoundsPlanRanges& InRanges, const FVoxelRetainedBoundsReadiness& Previous,
		const FVoxelRetainedBoundsReadiness& Current) const;
	void RememberVerifiedBounds(const FVoxelGenerationBoundsPlanRanges& InRanges, const FVoxelRetainedBoundsReadiness& Proof);
#if WITH_DEV_AUTOMATION_TESTS
	friend class FVoxelLocalPlanClosureTest;
	friend class FVoxelEnvironmentAttemptIsolationTest;
	friend class FVoxelGenerationGraphAdmissionTest;
	friend class FVoxelCoordinatorStorageCapacityTest;
	friend class FVoxelCoordinatorWakeLifetimeTest;
#endif
	struct FDonation
	{
		EVoxelWorkClass WorkClass = EVoxelWorkClass::Background;
		FVoxelTerrainServicePriority Priority;
		uint64 SubscriptionId = 0;
	};
	struct FPendingRequestStorage
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
		FVoxelTaskRequest Request;
	};
	// 状态目录只持有可空句柄；实际大请求仅在待入队时由原 Input 租约构造。
	struct FPendingRequest
	{
		FPendingRequest() = default;
		FPendingRequest(const FPendingRequest&) = delete;
		FPendingRequest& operator=(const FPendingRequest&) = delete;
		FPendingRequest(FPendingRequest&&) = default;
		FPendingRequest& operator=(FPendingRequest&&) = default;
		TSharedPtr<FPendingRequestStorage, ESPMode::ThreadSafe> Record;
		bool IsSet() const { return Record.IsValid(); }
		FVoxelTaskRequest& GetValue() { check(Record); return Record->Request; }
		const FVoxelTaskRequest& GetValue() const { check(Record); return Record->Request; }
	};
	struct FCoverageBatch;
	struct FState
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PrerequisitesLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> DonationsLease;
		FGuid PriorityNode;
		FGuid NextRegistration;
		FGuid NextDesired;
		FGuid PreviousAdmission;
		FGuid NextAdmission;
		FGuid WaitingPrerequisite;
		uint64 RegisteredClosureRevision = 0;
		TArray<FVoxelGenerationPlanDependency> Prerequisites;
		TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> PrerequisiteRetention;
		// 在原状态槽持有实际捕获与部分绑定，拒收不能重新创建任务正文。
		TSharedPtr<FVoxelTaskCustomPayload, ESPMode::ThreadSafe> PendingReadDependencies;
		FPendingRequest PendingRequest;
		EVoxelPlanDependencyState State = EVoxelPlanDependencyState::Missing;
		EVoxelWorkClass WorkClass = EVoxelWorkClass::Background;
		int32 SourcePriority = MAX_int32;
		double DistanceScore = MAX_dbl;
		double ForwardScore = 0.0;
		FVoxelTerrainServicePriority ServicePriority;
		FString Error;
		TMap<FVoxelGenerationConsumerKey, FDonation> Donations;
		// 原捐赠表内胜出项的订阅身份；自身优先级仍只保存在原图节点。
		uint64 BestDonationId = 0;
		uint64 AttemptId = 0;
		FCoverageBatch* CoverageBatch = nullptr;
		double AttemptFirstRunnableSeconds = -1.0;
		uint64 CapacityVersion = 0;
		uint64 TaskCapacityVersion = 0;
		uint64 TaskQueueVersion = 0;
		uint64 TaskQueueResourceVersion = 0;
		uint64 TaskQueueInputBytes = 0;
		double TaskQueueRetryAt = 0.0;
		FVoxelTerrainServicePriority TaskQueuePriority;
		EVoxelWorkClass TaskQueueWorkClass = EVoxelWorkClass::None;
		bool bAttemptPendingAdmission = false;
		bool bPrerequisiteRetentionPending = false;
		bool bWaitingCapacity = false;
		bool bWaitingTaskCapacity = false;
		bool bWaitingTaskQueueCapacity = false;
		bool bAdmissionLinked = false;
		bool bInFlight = false;
		bool bRegistering = false;
		bool bRegistrationPending = false;
		bool bHasObservedPrerequisites = false;
		bool bDesired = false;
		int32 PrerequisitesCapacity = 0;
		int32 DonationsCapacity = 0;
	};
	struct FSubscription
	{
		uint64 Id = 0;
		FGuid PreviousWake;
		FGuid NextWake;
		bool bWakePending = false;
		bool bHydrologyReady = false;
	};
	struct FConsumerState
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> DependenciesLease;
		TMap<FVoxelGenerationPlanDependency, FSubscription> Dependencies;
		TOptional<FVoxelTerrainServicePriority> DonationPriority;
		EVoxelWorkClass DonationWorkClass = EVoxelWorkClass::None;
		FGuid PriorityNode;
		FVoxelGenerationConsumerKey PreviousWake;
		FVoxelGenerationConsumerKey NextWake;
		FGuid WakeHead;
		FGuid WakeTail;
		int32 Capacity = 0;
		int32 MissingHydrology = 0;
		uint64 HydrologyRetirementRevision = 0;
		uint64 SubscriptionRevision = 0;
		bool bHydrologyReadinessTracked = false;
		bool bWakeQueued = false;
		FVoxelGenerationConsumerKey PreviousRetiring;
		FVoxelGenerationConsumerKey NextRetiring;
		int32 RetirementCursor = 0;
		bool bRetiring = false;
	};
	struct FStorage
	{
		struct FVerifiedBounds
		{
			FVoxelGenerationBoundsPlanRanges Ranges{};
			FVoxelRetainedBoundsReadiness Proof;
		};
		FVerifiedBounds VerifiedBounds[32];
		FVoxelGenerationPlanCoordinator* Owner = nullptr;
		TSharedPtr<FCoverageBatch, ESPMode::ThreadSafe> CoverageBatches;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> StatesLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ConsumersLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> FactsLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> EnvironmentLease;
		TMap<FVoxelGenerationPlanDependency, FState> States;
		TMap<FVoxelGenerationConsumerKey, FConsumerState> Consumers;
		TMap<FGuid, FVoxelGenerationPlanDependency> PriorityFacts;
		TMap<FVoxelGenerationConsumerKey, FVoxelGenerationConsumerKey> EnvironmentAttempts;
		FVoxelGenerationConsumerKey WakeHead;
		FVoxelGenerationConsumerKey WakeTail;
		FVoxelGenerationConsumerKey RetiringHead;
		FVoxelGenerationConsumerKey RetiringTail;
		FGuid AdmissionHead;
		FGuid AdmissionTail;
		int32 AdmissionCount = 0;
		int32 PendingRequestCount = 0;
		uint64 PendingRequestBytes = 0;
		int32 StatesCapacity = 0;
		int32 ConsumersCapacity = 0;
		int32 FactsCapacity = 0;
		int32 EnvironmentCapacity = 0;
		uint64 SubscriptionCancellations = 0;
		uint64 ForgottenInFlight = 0;
		uint64 CanceledResults = 0;
		uint64 DonationMutations = 0;
		uint64 DonationRescans = 0;
		uint64 DonationVerifications = 0;
		bool bQueuedPrioritiesDirty = false;
	};
	struct FDonationGrowth
	{
		FGuid Node;
		int32 Capacity = 0;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	};
	struct FClosureRegistration
	{
		explicit FClosureRegistration(FVoxelGenerationPlanCoordinator& InOwner);
		~FClosureRegistration();
		void Add(FState& InState);
		void Commit();
		FVoxelGenerationPlanCoordinator& Owner;
		TSharedPtr<FStorage, ESPMode::ThreadSafe> CapturedStorage;
		FGuid Head;
		bool bCommitted = false;
	};
	struct FClosureDemand
	{
		explicit FClosureDemand(FVoxelGenerationPlanCoordinator& InOwner);
		~FClosureDemand();
		void Add(const FVoxelGenerationPlanDependency& InDependency);
		bool Contains(const FVoxelGenerationPlanDependency& InDependency) const;
		FVoxelGenerationPlanCoordinator& Owner;
		TSharedPtr<FStorage, ESPMode::ThreadSafe> CapturedStorage;
		FGuid Head;
		int32 Count = 0;
	};
	template<typename KeyType, typename ValueType>
	bool PrepareMap(TMap<KeyType, ValueType>& InMap, int32 InRequired, int32& InCapacity,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease, FString& OutError);
	static void VisitControlSources(const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit);
	bool PrepareStorage(FString& OutError);
	bool PreparePrerequisites(FState& InState, int32 InRequired, FString& OutError);
	bool GetPrerequisiteRange(const FVoxelGenerationPlanDependency& InDependency, FIntPoint& OutMin,
		FIntPoint& OutMax, int32& OutCount, FString& OutError) const;
	bool SetFactDependencies(const FVoxelGenerationPlanDependency& InDependency, FString& OutError);
	void LinkConsumerWake(const FVoxelGenerationConsumerKey& InConsumer, FConsumerState& InState);
	void UnlinkConsumerWake(FConsumerState& InState);
	void UnlinkRetiringConsumer(FConsumerState& InState);
	int32 AdvanceRetiringConsumers(double InDeadline, int32 InMaximumEdges);
	void UnlinkSubscriptionWake(FConsumerState& InConsumer, FSubscription& InSubscription);

	void ResolveDonations(FState& InOutState);
	void UpdateDonation(FState& InOutState, const FVoxelGenerationConsumerKey& InConsumer, const FDonation& InDonation);
	void ApplyDonationPriority(FState& InOutState, const FVoxelTerrainServicePriority& InPriority,
		EVoxelWorkClass InWorkClass, uint64 InBestDonationId);
	void RecordDonationMutation(const FState& InState);
	void RemoveSubscription(const FVoxelGenerationPlanDependency& InDependency,
		const FVoxelGenerationConsumerKey& InConsumer, uint64 InSubscriptionId);
	void WakeConsumers(const FVoxelGenerationPlanDependency& InDependency);
	FVoxelGenerationConsumerKey EnvironmentConsumer(const FVoxelGenerationBounds& InBounds, bool bInColumn);
	bool IsCached(const FVoxelGenerationPlanDependency& InDependency) const;
	FVoxelTaskStamp MakeTaskStamp(const FVoxelGenerationPlanDependency& InDependency, uint64 InAttempt) const;
	bool Queue(const FVoxelGenerationPlanDependency& InDependency, FState& InOutState);
	int32 TryQueueCoverageBatch(const FVoxelGenerationPlanDependency& InFirst, FState& InState,
		int32 InMaximumAdditional, double InDeadline);
	void FinishCoverageBatch(FCoverageBatch& InBatch, FVoxelTaskResult* InResult);
	bool CancelCoverageMember(const FState& InState, FVoxelTaskStamp* OutEmptyBatch = nullptr);
	void GetCoverageBatchPriority(const FVoxelTaskStamp& InStamp, EVoxelWorkClass& OutClass,
		FVoxelTerrainServicePriority& OutPriority) const;
	static constexpr uint32 CoverageBatchRevision = MAX_uint8;
	void LinkPendingAdmission(FState& InState);
	void WakePrerequisiteWaiters(const FGuid& InPrerequisite);
	void UnlinkPendingAdmission(FState& InState);
	void ClearPendingRequest(FState& InState);
	bool PreparePendingRequest(const FVoxelGenerationPlanDependency& InDependency, FState& InState);
	TSharedPtr<FPendingRequestStorage, ESPMode::ThreadSafe> DetachPendingRequest(FState& InState);
	void AttachPendingRequest(FState& InState, TSharedPtr<FPendingRequestStorage, ESPMode::ThreadSafe> InRecord);
	void FailAdmission(const FVoxelGenerationPlanDependency& InDependency, FState& InState,
		const FString& InError, EVoxelTaskBlockReason InReason);
	void WaitForTaskAdmission(FState& InState, uint64 InVersion, EVoxelTaskBlockReason InReason);
	void RejectTaskBinding(const FVoxelGenerationPlanDependency& InDependency, FState& InState,
		const FString& InError, uint64 InVersion);
	int32 AdvancePendingAdmissions(double InDeadline, int32 InMaximumFacts);
	void RefreshQueuedPriorities();
	bool RegisterClosure(const FVoxelGenerationPlanDependency& InDependency, FClosureRegistration& InRegistration, FString& OutError);
	void AdvancePriorityDonations();
	void LogStorageDiagnostics(double InNow);
	void ForgetFact(const FVoxelGenerationPlanDependency& InDependency, bool bReleasePrerequisites = true);
	const FVoxelGenerationPlanDependency* FindMissingPrerequisite(const FState& InState) const;

	FVoxelTaskScheduler& Scheduler;
	TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config;
	TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> Cache;
	uint64 WorldEpoch = 0;
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey ControlConsumer;
	TSharedPtr<FStorage, ESPMode::ThreadSafe> Storage;
	FVoxelTerrainDependencyPriority PriorityGraph;
	// 环境请求按空间键保持在途身份；释放后再次请求必须使用新代，拒绝旧唤醒。
	uint64 NextEnvironmentAttempt = 0;
	TFunction<void(const FVoxelGenerationConsumerKey&)> ConsumerWakeCallback;
	FGuid EnvironmentOwnerId = FGuid::NewGuid();
	uint64 EnvironmentOwnerIncarnation = 1;
	uint64 NextSubscriptionId = 0;
	uint64 TopologyRevision = 1;
	uint64 NextAttemptId = 0;
	double NextStorageDiagnosticSeconds = 0.0;
	bool bDependencyStorageLogged = false;
};
