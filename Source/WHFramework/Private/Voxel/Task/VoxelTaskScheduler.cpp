#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Task/VoxelWorkerCpuBenchmark.h"
#include "Voxel/Task/VoxelTerrainParallel.h"
#include "Async/AsyncWork.h"

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "Misc/IQueuedWork.h"
#include "Misc/QueuedThreadPool.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/MiscTrace.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"

#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "Voxel/Geometry/VoxelSectionMesher.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Rendering/VoxelMacroTerrain.h"
#include "Voxel/Rendering/VoxelSurfaceProxy.h"
#include "Voxel/Rendering/VoxelWaterView.h"
#include "Voxel/Save/VoxelDeltaTypes.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/Rendering/VoxelTerrainFrameContext.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include <atomic>

namespace
{
	thread_local FQueuedThreadPool* CurrentTerrainPool = nullptr;
	// 专用池中的外层任务和已预留的行批共用名额，避免多个区段同时向同一批空闲线程投递。
	std::atomic<int32> TerrainOccupiedLanes{0};
	std::atomic<int32> TerrainQueuedOuterTasks{0};

	struct FTerrainRangeTask : FNonAbandonableTask
	{
		TFunctionRef<void()> RunBatches;

		explicit FTerrainRangeTask(TFunctionRef<void()> InRunBatches)
			: RunBatches(InRunBatches)
		{
		}

		void DoWork()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TerrainRangeHelper);
			RunBatches();
			TerrainOccupiedLanes.fetch_sub(1, std::memory_order_relaxed);
		}

		TStatId GetStatId() const { RETURN_QUICK_DECLARE_CYCLE_STAT(FTerrainRangeTask, STATGROUP_ThreadPoolAsyncTasks); }
	};
}

void VoxelTerrainParallel::ForRanges(int32 Count, int32 MinimumBatch, TFunctionRef<void(int32, int32)> Body)
{
	constexpr int32 MaxLanes = 16;
	check(Count >= 0 && MinimumBatch > 0);
	const int32 PoolSize = CurrentTerrainPool ? CurrentTerrainPool->GetNumThreads() : 0;
	const int32 DesiredHelpers = FMath::Min3(Count / MinimumBatch, MaxLanes, PoolSize) - 1;
	if (DesiredHelpers <= 0) { Body(0, Count); return; }
	int32 Occupied = TerrainOccupiedLanes.load(std::memory_order_relaxed);
	int32 HelperCount;
	do
	{
		HelperCount = FMath::Min(DesiredHelpers, PoolSize - Occupied);
		if (HelperCount <= 0) { Body(0, Count); return; }
	} while (!TerrainOccupiedLanes.compare_exchange_weak(Occupied, Occupied + HelperCount, std::memory_order_relaxed));
	// 高度缓存命中和重算的行成本不同。各线程领完一批继续领取，已完成的线程可服务其他区段。
	const int32 BatchCount = FMath::Min(Count / MinimumBatch, (1 + HelperCount) * 4);
	std::atomic<int32> NextBatch{0};
	const auto RunBatches = [&]()
	{
		for (int32 Batch = NextBatch.fetch_add(1, std::memory_order_relaxed); Batch < BatchCount;
			Batch = NextBatch.fetch_add(1, std::memory_order_relaxed))
		{
			const int32 Begin = int32(int64(Count) * Batch / BatchCount);
			const int32 End = int32(int64(Count) * (Batch + 1) / BatchCount);
			Body(Begin, End);
		}
	};
	TOptional<FAsyncTask<FTerrainRangeTask>> Helpers[MaxLanes - 1];
	for (int32 Index = 0; Index < HelperCount; ++Index)
	{
		auto& Work = Helpers[Index].Emplace(RunBatches);
		Work.StartBackgroundTask(CurrentTerrainPool, EQueuedWorkPriority::Low);
	}
	RunBatches();
	for (int32 Index = 0; Index < HelperCount; ++Index)
	{
		Helpers[Index]->EnsureCompletion(true);
	}
}

struct FVoxelTaskExecutionReservation
{
	struct FQueuedTerrainWork final : IQueuedWork
	{
		FQueuedTerrainWork(FVoxelTaskScheduler::FTaskBody InBody, FQueuedThreadPool* InPool)
			: Pool(InPool), Body(MoveTemp(InBody)), Completion(TEXT("Voxel terrain worker completion"))
		{
			TerrainQueuedOuterTasks.fetch_add(1, std::memory_order_relaxed);
		}

		virtual void DoThreadedWork() override
		{
			{
				TGuardValue<FQueuedThreadPool*> WorkerScope(CurrentTerrainPool, Pool);
				TerrainOccupiedLanes.fetch_add(1, std::memory_order_relaxed);
				TerrainQueuedOuterTasks.fetch_sub(1, std::memory_order_relaxed);
				Body();
				TerrainOccupiedLanes.fetch_sub(1, std::memory_order_relaxed);
			}
			UE::Tasks::FTaskEvent Done = MoveTemp(Completion);
			// 先释放后台捕获，再通知主线程退休原生任务与授额。
			delete this;
			Done.Trigger();
		}

		virtual void Abandon() override
		{
			Body.Slot->Cancel.Store(true);
			DoThreadedWork();
		}

		FQueuedThreadPool* Pool;
		FVoxelTaskScheduler::FTaskBody Body;
		UE::Tasks::FTaskEvent Completion;
	};

	// Slot 的函数、结果、错误缓冲与共享控制器沿原租约存活。
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> NativeLease;
	FVoxelGenerationConsumerKey Consumer;
	uint64 ErrorBytes = 0;
	bool bUseDedicatedWorker = false;
	FVoxelTaskScheduler::FSlot Slot;
};

namespace
{
	constexpr TCHAR TaskBudgetError[] = TEXT("Oversized: voxel task result exceeds its declared unleased budget");
	constexpr TCHAR TaskReceiptCapacityError[] = TEXT("CapacityUnachievable: voxel task receipt");
	constexpr TCHAR TaskReceiptRequestError[] = TEXT("InvalidRequest: voxel task receipt");
	static_assert(UE_ARRAY_COUNT(TaskReceiptCapacityError) <= UE_ARRAY_COUNT(TaskBudgetError));
	static_assert(UE_ARRAY_COUNT(TaskReceiptRequestError) <= UE_ARRAY_COUNT(TaskBudgetError));
	TAutoConsoleVariable<int32> CVarVoxelDedicatedWorkerPool(TEXT("voxel.DedicatedWorkerPool"), 1,
		TEXT("Use dedicated terrain computation threads for newly initialized voxel schedulers."));

	struct FSchedulerAllocation
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		TSharedPtr<FQueuedThreadPool> TerrainWorkers;
		bool bTerrainBackendConfigured = false;
	};

	constexpr SIZE_T SchedulerAllocationOffset = Align(sizeof(FSchedulerAllocation), alignof(FVoxelTaskScheduler));
	constexpr uint32 SchedulerAllocationAlignment = FMath::Max(alignof(FSchedulerAllocation), alignof(FVoxelTaskScheduler));
	FSchedulerAllocation& GetSchedulerAllocation(FVoxelTaskScheduler& InScheduler)
	{
		return *reinterpret_cast<FSchedulerAllocation*>(reinterpret_cast<uint8*>(&InScheduler) - SchedulerAllocationOffset);
	}

	TSharedPtr<FQueuedThreadPool> AcquireTerrainWorkerPool()
	{
		check(IsInGameThread());
		static TWeakPtr<FQueuedThreadPool> ProcessPool;
		if (auto Existing = ProcessPool.Pin()) return Existing;
		TSharedPtr<FQueuedThreadPool> Pool = MakeShareable(FQueuedThreadPool::Allocate());
		const int32 Threads = FMath::Clamp(FPlatformMisc::NumberOfCoresIncludingHyperthreads(), 1, 4096);
		if (!Pool->Create(Threads, 1024 * 1024, TPri_Normal, TEXT("VoxelTerrain")))
		{
			UE_LOG(LogTemp, Warning, TEXT("Voxel terrain worker pool creation failed; using UE shared workers"));
			return nullptr;
		}
		ProcessPool = Pool;
		UE_LOG(LogTemp, Display, TEXT("Voxel terrain worker pool ready: threads=%d"), Pool->GetNumThreads());
		return Pool;
	}

#if WITH_EDITOR
	FAutoConsoleCommand BenchmarkWorkerCpuCommand(TEXT("voxel.BenchmarkWorkerCPU"),
		TEXT("Compare the editor terrain pool with Voxel Independent Worker using identical CPU work."),
		FConsoleCommandDelegate::CreateLambda([] { FVoxelWorkerCpuBenchmark::Schedule(AcquireTerrainWorkerPool()); }));
#endif

	bool IsDedicatedTerrainWork(const FVoxelTaskRequest& InRequest)
	{
		switch (InRequest.Kind)
		{
		case EVoxelTaskKind::GenerateExactBase:
		case EVoxelTaskKind::BuildCollision:
		case EVoxelTaskKind::BuildFineMesh:
		case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildSurface:
		case EVoxelTaskKind::BuildWater:
		case EVoxelTaskKind::BuildMacro:
		case EVoxelTaskKind::BuildViewCoverage:
		case EVoxelTaskKind::BuildInterest:
		case EVoxelTaskKind::BuildGenerationPlan:
		case EVoxelTaskKind::GenerateSurface:
		case EVoxelTaskKind::GenerateMacro:
			return true;
		case EVoxelTaskKind::ProjectBackground:
			return InRequest.bTerrainDataOnly;
		default:
			return false;
		}
	}

	struct FReceiptDeleter
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		void operator()(FVoxelTerrainWorkReceipt* InReceipt) const
		{
			delete InReceipt;
		}
	};
	bool IsVisualWorkClass(const EVoxelWorkClass InClass)
	{
		switch (InClass)
		{
		case EVoxelWorkClass::Visible:
		case EVoxelWorkClass::Boundary:
		case EVoxelWorkClass::Exploration:
		case EVoxelWorkClass::Background:
			return true;
		default:
			return false;
		}
	}

	bool IsCriticalRepresentationWork(const FVoxelTaskRequest& InRequest)
	{
		if (InRequest.WorkClass != EVoxelWorkClass::Critical) return false;
		switch (InRequest.Kind)
		{
		case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh:
		case EVoxelTaskKind::BuildSurface:
		case EVoxelTaskKind::BuildWater:
		case EVoxelTaskKind::BuildMacro:
			return true;
		case EVoxelTaskKind::BuildViewCoverage:
			return InRequest.bPublicationContinuation;
		default:
			return false;
		}
	}

int32 TerrainLane(const FVoxelTaskRequest& Request)
	{
		if (Request.WorkClass == EVoxelWorkClass::Critical) return static_cast<int32>(EVoxelTaskServiceLane::Critical);
		switch (Request.Kind)
		{
		case EVoxelTaskKind::GenerateExactBase:
		case EVoxelTaskKind::BuildCollision:
		case EVoxelTaskKind::DecodeOverlay: return static_cast<int32>(EVoxelTaskServiceLane::Exact);
		case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh: return static_cast<int32>(EVoxelTaskServiceLane::Fine);
		case EVoxelTaskKind::GenerateSurface: return static_cast<int32>(EVoxelTaskServiceLane::SurfaceData);
		case EVoxelTaskKind::GenerateMacro: return static_cast<int32>(EVoxelTaskServiceLane::MacroData);
		case EVoxelTaskKind::BuildViewCoverage: return static_cast<int32>(EVoxelTaskServiceLane::Coverage);
		case EVoxelTaskKind::BuildSurface:
		case EVoxelTaskKind::BuildWater: return static_cast<int32>(EVoxelTaskServiceLane::SurfaceMesh);
		case EVoxelTaskKind::BuildMacro: return static_cast<int32>(EVoxelTaskServiceLane::MacroMesh);
		default: return static_cast<int32>(EVoxelTaskServiceLane::Other);
		}
	}

	bool IsCoarseTerrainKind(const EVoxelTaskKind InKind)
	{
		return
			InKind == EVoxelTaskKind::BuildSurface ||
			InKind == EVoxelTaskKind::BuildMacro;
	}

	bool IsRepresentationDataKind(const EVoxelTaskKind InKind)
	{
		return InKind == EVoxelTaskKind::GenerateSurface || InKind == EVoxelTaskKind::GenerateMacro;
	}

	bool UsesStableExactAdmission(const EVoxelTaskKind InKind)
	{
		return InKind == EVoxelTaskKind::GenerateExactBase || InKind == EVoxelTaskKind::DecodeOverlay ||
			InKind == EVoxelTaskKind::BuildCollision;
	}

	int64 CompletionCapacityPerBand(const FVoxelTaskBudget& InBudget)
	{
		// 每个服务带保留一帧提交缓冲和一批执行名额，前置接纳与后台开工共用此额度。
		return int64(InBudget.MaxCompletedResultsPerFrame) + InBudget.MaxConcurrentTasks;
	}

	int32 TerrainPriorityBand(const FVoxelTaskRequest& Request)
	{
		if (Request.TerrainStage != INDEX_NONE) return Request.TerrainStage;
		switch (Request.Kind)
		{
		case EVoxelTaskKind::BuildViewCoverage:
		case EVoxelTaskKind::GenerateExactBase:
		case EVoxelTaskKind::DecodeOverlay:
		case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh:
			return 0;
		case EVoxelTaskKind::GenerateSurface:
		case EVoxelTaskKind::BuildSurface:
		case EVoxelTaskKind::BuildWater:
			return 2;
		case EVoxelTaskKind::GenerateMacro:
		case EVoxelTaskKind::BuildMacro:
			return 3;
		default:
			return Request.WorkClass >= EVoxelWorkClass::Critical &&
				Request.WorkClass <= EVoxelWorkClass::Interactive ? -1 : 4;
		}
	}

	int32 TerrainMeshStage(const EVoxelTaskKind InKind, const EVoxelWorkClass InClass,
		const int32 InStage, const bool bInPublicationContinuation = false, const bool bInTerrainDataOnly = false)
	{
		if (bInTerrainDataOnly) return INDEX_NONE;
		if (InClass == EVoxelWorkClass::Critical && !IsRepresentationDataKind(InKind))
			return 0;
		switch (InKind)
		{
		case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh: return 0;
		case EVoxelTaskKind::BuildSurface:
		case EVoxelTaskKind::BuildWater: return 2;
		case EVoxelTaskKind::BuildMacro: return 3;
		case EVoxelTaskKind::BuildViewCoverage: return bInPublicationContinuation ? InStage : INDEX_NONE;
		default: return INDEX_NONE;
		}
	}

	bool IsBackgroundTerrainWork(const EVoxelTaskKind InKind, const EVoxelWorkClass InClass, const int32 InStage)
	{
		if (InClass == EVoxelWorkClass::Critical)
			return false;
		if (IsRepresentationDataKind(InKind)) return true;
		if (InKind == EVoxelTaskKind::BuildViewCoverage && InStage > 0) return true;
		if (TerrainMeshStage(InKind, InClass, InStage) > 0) return true;
		return (InKind == EVoxelTaskKind::BuildGenerationPlan || InKind == EVoxelTaskKind::ProjectBackground) &&
			InClass >= EVoxelWorkClass::Background;
	}

}

bool FVoxelTaskStamp::operator==(const FVoxelTaskStamp& InOther) const
{
	return OwnerId == InOther.OwnerId && OwnerIncarnation == InOther.OwnerIncarnation &&
		WorldEpoch == InOther.WorldEpoch &&
		Token == InOther.Token &&
		Revision == InOther.Revision &&
		GeometryRevision == InOther.GeometryRevision &&
		bHasGeometryIdentity == InOther.bHasGeometryIdentity &&
		(!bHasGeometryIdentity || GeometryIdentity == InOther.GeometryIdentity) &&
		Section == InOther.Section &&
		ViewKey == InOther.ViewKey &&
		SurfaceKey == InOther.SurfaceKey &&
		MacroKey == InOther.MacroKey &&
		RegistryRevision == InOther.RegistryRevision &&
		ShapeRevision == InOther.ShapeRevision &&
		NeighborRevision == InOther.NeighborRevision;
}

FVoxelTaskResult& FVoxelTaskResult::operator=(FVoxelTaskResult&& InOther)
{
	if (this != &InOther)
	{
		this->~FVoxelTaskResult();
		new(this) FVoxelTaskResult(MoveTemp(InOther));
	}
	return *this;
}

void FVoxelTaskRequest::ReleaseExecutionBindings()
{
	Execute = nullptr;
	GetBlockReason = nullptr;
	ExecuteBindingLease.Reset();
	BlockBindingLease.Reset();
	ExecuteBindingBytes = 0;
	BlockBindingBytes = 0;
	ExecuteBindingCount = 0;
	BlockBindingCount = 0;
	bExecuteBound = false;
	bBlockBound = false;
}

FVoxelTaskRequest& FVoxelTaskRequest::operator=(FVoxelTaskRequest&& InOther)
{
	if (this != &InOther)
	{
		this->~FVoxelTaskRequest();
		new(this) FVoxelTaskRequest(MoveTemp(InOther));
	}
	return *this;
}

#if WITH_DEV_AUTOMATION_TESTS
FVoxelTaskRequest FVoxelTaskRequest::MakePriorityCopy() const
{
	FVoxelTaskRequest Copy;
	Copy.Stamp = Stamp;
	Copy.Kind = Kind;
	Copy.WorkClass = WorkClass;
	Copy.SourcePriority = SourcePriority;
	Copy.TerrainStage = TerrainStage;
	Copy.bPublicationContinuation = bPublicationContinuation;
	Copy.bTerrainDataOnly = bTerrainDataOnly;
	Copy.DistanceScore = DistanceScore;
	Copy.ForwardScore = ForwardScore;
	Copy.SourceStableKey = SourceStableKey;
	Copy.ServiceBand = ServiceBand;
	Copy.FirstRunnableSeconds = FirstRunnableSeconds;
	Copy.QueuedAt = QueuedAt;
	Copy.Sequence = Sequence;
	Copy.InputBytes = InputBytes;
	Copy.ReservedBytes = ReservedBytes;
	return Copy;
}
#endif

bool FVoxelTaskScheduler::FNativeTask::CanRetire() const
{
	return !Pimpl || (Pimpl->IsCompleted() && Pimpl->GetRefCount(std::memory_order_acquire) == 1);
}

void FVoxelTaskScheduler::FNativeTask::Retire()
{
	check(CanRetire());
	Pimpl.SafeRelease();
}

void FVoxelTaskScheduler::FTaskBody::operator()() const
{
	FVoxelTaskRequest& Request = Slot->Request;
	FVoxelGenerationConsumerScope ConsumerScope(Request.GenerationConsumer);
	const auto* Resources = Request.BindingResources.Get();
	FVoxelGenerationRequiredSourceScope NativeSources(Resources, Slot.Get(),
		[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
		{
			const auto& Source = *static_cast<const FSlot*>(Context);
			const auto* Ledger = Source.Request.BindingResources.Get();
			for (const auto* Lease : {Source.SlotLease.Get(), Source.BudgetErrorLease.Get(),
				Source.Request.ExecuteBindingLease.Get(), Source.Request.ApplyBindingLease.Get(), Source.Request.BlockBindingLease.Get()})
				if (Ledger && Lease && Lease->IsOwnedBy(*Ledger)) FVoxelGenerationRequiredSourceScope::VisitLease(Lease, Visit);
		});
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TaskExecute);
	const double Start = FPlatformTime::Seconds();
	[[maybe_unused]] bool bExtendedImmediate = false;
	if (!Slot->Cancel.Load())
	{
		for (;;)
		{
			Slot->Result = Request.Execute(Slot->Cancel);
			if (!Request.bResumable || !Slot->Result.bSuccess || !Slot->Result.bContinue ||
				!Slot->Result.bContinueImmediately || Slot->Result.bCanceled || Slot->Cancel.Load()) break;
			const double Now = FPlatformTime::Seconds();
			if (Now < Start + 0.008) continue;
			// 仅以本任务自己的即时进展续跑；GT 有新工作或共享专用池繁忙时重新参与公平选择。
			if (Now >= Start + 0.016 || !InitialPlanSpareCapacity || !InitialPlanSpareCapacity->Load() ||
				TerrainQueuedOuterTasks.load(std::memory_order_relaxed) != 0 ||
				TerrainOccupiedLanes.load(std::memory_order_relaxed) >= CurrentTerrainPool->GetNumThreads()) break;
			bExtendedImmediate = true;
		}
	}
	const double End = FPlatformTime::Seconds();
	Slot->Result.Stamp = Stamp;
	Slot->Result.Kind = Request.Kind;
	Slot->Result.bCanceled |= Slot->Cancel.Load();
	Slot->Result.QueueMilliseconds = FMath::Max(0.0, (Start - Request.QueuedAt) * 1000.0);
	Slot->Result.ExecuteMilliseconds = FMath::Max(0.0, (End - Start) * 1000.0) + Request.AccumulatedExecuteMilliseconds;
	Slot->ExecuteMicroseconds = FMath::Max(0.0, (End - Start) * 1000000.0);
	const uint64 ResultBytes = Slot->Result.ResultBytes();
	const uint64 AccountedBytes = Slot->Result.GetResourceAccountedBytes();
	if (ResultBytes > Request.ReservedBytes && ResultBytes - Request.ReservedBytes > AccountedBytes)
	{
		FVoxelTaskResult ErrorResult;
		ErrorResult.Stamp = Stamp;
		ErrorResult.Kind = Request.Kind;
		ErrorResult.bCanceled = Slot->Result.bCanceled;
		ErrorResult.QueueMilliseconds = Slot->Result.QueueMilliseconds;
		ErrorResult.ExecuteMilliseconds = Slot->Result.ExecuteMilliseconds;
		ErrorResult.RejectedResultBytes = ResultBytes;
		ErrorResult.RejectedAccountedBytes = AccountedBytes;
		ErrorResult.RejectedPayloadBytes = Slot->Result.CustomPayload ? Slot->Result.CustomPayload->GetAllocatedBytes() : 0;
		ErrorResult.RejectedPayloadAccountedBytes = Slot->Result.CustomPayload ? Slot->Result.CustomPayload->GetResourceAccountedBytes() : 0;
		ErrorResult.RejectedInputLeaseBytes = Slot->Result.InputResourceLease ? Slot->Result.InputResourceLease->Bytes() : 0;
		ErrorResult.RejectedOutputLeaseBytes = Slot->Result.OutputResourceLease ? Slot->Result.OutputResourceLease->Bytes() : 0;
#if !UE_BUILD_SHIPPING
		UE_LOG(LogTemp, Error, TEXT("Voxel result accounting rejected: kind=%d epoch=%llu owner=%08x%08x%08x%08x token=%llu actual=%llu reserved=%llu accounted=%llu deficit=%llu payload=%llu payloadAccounted=%llu inputLease=%llu outputLease=%llu"),
			int32(Request.Kind), Stamp.WorldEpoch, Stamp.OwnerId.A, Stamp.OwnerId.B, Stamp.OwnerId.C, Stamp.OwnerId.D, Stamp.Token,
			ResultBytes, Request.ReservedBytes, AccountedBytes, ResultBytes - Request.ReservedBytes - AccountedBytes,
			ErrorResult.RejectedPayloadBytes, ErrorResult.RejectedPayloadAccountedBytes,
			ErrorResult.RejectedInputLeaseBytes, ErrorResult.RejectedOutputLeaseBytes);
		if (Slot->Result.CustomPayload) Slot->Result.CustomPayload->LogResourceAccounting(Stamp);
#endif
		ErrorResult.Error = MoveTemp(Slot->BudgetError);
		ErrorResult.InputResourceLease = Slot->BudgetErrorLease;
		Slot->Result = MoveTemp(ErrorResult);
	}
	const bool bContinue = Request.bResumable && Slot->Result.bSuccess && Slot->Result.bContinue &&
		!Slot->Result.bCanceled && !Slot->Cancel.Load();
#if CPUPROFILERTRACE_ENABLED
	if (Request.Kind == EVoxelTaskKind::BuildGenerationPlan && UE_TRACE_CHANNELEXPR_IS_ENABLED(CpuChannel))
	{
		const TCHAR* Outcome;
		if (bContinue && Slot->Result.bContinueImmediately)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceImmediateAtDeadline);
			Outcome = TEXT("ImmediateAtDeadline");
		}
		else if (bContinue)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceNeedsRetry);
			Outcome = TEXT("NeedsRetry");
		}
		else if (Slot->Result.Error.StartsWith(TEXT("DependencyNotReady")))
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceMissingDependencies);
			Outcome = TEXT("MissingDependencies");
		}
		else if (Slot->Result.bSuccess && !Slot->Result.bCanceled)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceReadyToApply);
			Outcome = TEXT("ReadyToApply");
		}
		else
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceFailedOrCanceled);
			Outcome = TEXT("FailedOrCanceled");
		}
		if (bExtendedImmediate)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceUsedSpareCapacity);
		}
		TRACE_BOOKMARK(TEXT("VoxelPlanSlice epoch=%llu owner=%08x%08x%08x%08x incarnation=%llu plan=%u key=(%d,%d,%d) attempt=%llu outcome=%s extended=%d"),
			Stamp.WorldEpoch, Stamp.OwnerId.A, Stamp.OwnerId.B, Stamp.OwnerId.C, Stamp.OwnerId.D, uint64(Stamp.OwnerIncarnation),
			uint32(Stamp.Revision), Stamp.Section.X, Stamp.Section.Y, Stamp.Section.Z, Stamp.Token, Outcome, int32(bExtendedImmediate));
	}
#endif
	if (!bContinue)
	{
		// 最终结果持有自身正文；后台计算结束即释放仅供执行的捕获与工作区。
		Request.ReleaseExecutionBindings();
	}
}

uint64 FVoxelTaskResult::ResultBytes() const
{
	uint64 Bytes =
		static_cast<uint64>(BaseBlocks.Num()) * sizeof(FVoxelBlockState) +
		Payload.Num();

	Bytes += Collision ? Collision->Bytes() : 0;
	Bytes += FineMesh ? FineMesh->Bytes() : 0;
	Bytes += SurfaceMesh ? SurfaceMesh->Bytes() : 0;
	Bytes += WaterMesh ? WaterMesh->Bytes() : 0;
	Bytes += MacroMesh ? MacroMesh->Bytes() : 0;

	if (Surface)
	{
		Bytes += sizeof(FVoxelSurfaceTileData) + Surface->GroundZ.GetAllocatedSize() +
			Surface->WaterZ.GetAllocatedSize() + Surface->SurfaceStates.GetAllocatedSize() +
			Surface->Biome.GetAllocatedSize() + Surface->Flags.GetAllocatedSize() + Surface->DistantCells.GetAllocatedSize() +
			Surface->RiverWetMask.GetAllocatedSize() + Surface->SampledShards.GetAllocatedSize() + Surface->UnsampledColumns.GetAllocatedSize();
	}
	if (Water)
	{
		Bytes += sizeof(FVoxelWaterSurfaceTileData) + Water->GroundZ.GetAllocatedSize() +
			Water->WaterZ.GetAllocatedSize() + Water->WaterKind.GetAllocatedSize() + Water->RiverWetMask.GetAllocatedSize();
	}
	if (Macro)
	{
		Bytes += sizeof(FVoxelMacroTileData) + Macro->Height.GetAllocatedSize() + Macro->WaterHeight.GetAllocatedSize() +
			Macro->WaterKind.GetAllocatedSize() +
			Macro->RiverWetMask.GetAllocatedSize() +
			Macro->SurfaceStates.GetAllocatedSize() + Macro->ForestCoverage.GetAllocatedSize() +
			Macro->LargeStructures.GetAllocatedSize() + Macro->DistantCells.GetAllocatedSize() +
			Macro->SampledShards.GetAllocatedSize() + Macro->UnsampledColumns.GetAllocatedSize();
	}

	Bytes += OverlayReadResult ? OverlayReadResult->AllocatedBytes() : 0;

	if (PersistentSection)
	{
		Bytes += VoxelBoundedAllocation::WorkerSharedBytes<FVoxelPersistentSection>() +
			PersistentSection->Blocks.GetAllocatedSize() + PersistentSection->Entities.GetAllocatedSize();

		for (const TPair<int32, FVoxelBlockEntityState>& Pair :
			PersistentSection->Entities)
		{
			Bytes += Pair.Value.Payload.GetAllocatedSize();
		}
	}

	Bytes +=
		CustomPayload
			? CustomPayload->GetAllocatedBytes()
			: 0;

	return Bytes;
}

uint64 FVoxelTaskResult::GetResourceAccountedBytes() const
{
	const FVoxelTerrainResourceLease* Leases[13] = {};
	int32 Count = 0;
	uint64 Bytes = CustomPayload ? CustomPayload->GetResourceAccountedBytes() : 0;
	Bytes += OverlayReadResult ? OverlayReadResult->ResourceAccountedBytes : 0;
	const auto Add = [&](const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& Lease)
	{
		if (!Lease) return;
		for (int32 Index = 0; Index < Count; ++Index) if (Leases[Index] == Lease.Get()) return;
		check(Count < UE_ARRAY_COUNT(Leases));
		Leases[Count++] = Lease.Get();
		Bytes += Lease->Bytes();
	};
	Add(InputResourceLease);
	Add(OutputResourceLease);
	if (PersistentSection) Add(PersistentSection->ResourceLease);
	if (Surface) Add(Surface->ResourceLease);
	if (Water) Add(Water->ResourceLease);
	if (Macro) Add(Macro->ResourceLease);
	if (FineMesh) Add(FineMesh->ResourceLease);
	if (SurfaceMesh) Add(SurfaceMesh->ResourceLease);
	if (WaterMesh) Add(WaterMesh->ResourceLease);
	if (MacroMesh) Add(MacroMesh->ResourceLease);
	return Bytes;
}

#if WITH_DEV_AUTOMATION_TESTS
FVoxelTaskScheduler::FVoxelTaskScheduler()
	: TerrainResources(MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>())
	, RuntimeResources(MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>())
{
}

FVoxelTaskScheduler::FVoxelTaskScheduler(const bool bInAllowPassive)
	: FVoxelTaskScheduler()
{
	bAllowPassive = bInAllowPassive;
}

void* FVoxelTaskScheduler::operator new(const size_t InSize)
{
	check(InSize == sizeof(FVoxelTaskScheduler));
	void* Allocation = FMemory::Malloc(SchedulerAllocationOffset + InSize, SchedulerAllocationAlignment);
	::new(Allocation) FSchedulerAllocation;
	return static_cast<uint8*>(Allocation) + SchedulerAllocationOffset;
}
#endif

FVoxelTaskScheduler::FVoxelTaskScheduler(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InTerrainResources,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InRuntimeResources,
	const FVoxelGenerationConsumerKey& InControlConsumer, const uint64 InRootInputBytes)
	: ControlConsumer(InControlConsumer)
	, RootInputBytes(InRootInputBytes)
	, TerrainResources(InTerrainResources)
	, RuntimeResources(InRuntimeResources)
	, StatisticsOwnerId(InControlConsumer.OwnerId)
{
}

bool FVoxelTaskScheduler::Create(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InTerrainResources,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InRuntimeResources,
	const FVoxelGenerationConsumerKey& InControlConsumer, TUniquePtr<FVoxelTaskScheduler>& OutScheduler, FString& OutError)
{
	if (!InControlConsumer.IsValid() || InControlConsumer != FVoxelGenerationConsumerKey::Section(
		InControlConsumer.WorldEpoch, InControlConsumer.OwnerId, 1, {}, 1) ||
		InTerrainResources->Snapshot().RootInputBytes == 0 || InRuntimeResources->Snapshot().RootInputBytes == 0 ||
		InTerrainResources->GetControlConsumer() != InControlConsumer || InRuntimeResources->GetControlConsumer() != InControlConsumer)
	{
		OutError = TEXT("InvalidConsumer: scheduler bootstrap requires original bound ledgers and control identity");
		return false;
	}
	const uint64 RootBytes = FMemory::QuantizeSize(SchedulerAllocationOffset + sizeof(FVoxelTaskScheduler), SchedulerAllocationAlignment);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RootLease;
	const bool bOriginalPrevious = OutScheduler && &OutScheduler->TerrainResources.Get() == &InTerrainResources.Get();
	const uint64 PreviousRootBytes = bOriginalPrevious ? OutScheduler->RootInputBytes : 0;
	const auto Admission = InTerrainResources->TryAcquire(InControlConsumer, EVoxelTerrainResourcePool::Input,
		RootBytes, RootLease, 0, PreviousRootBytes, int32(PreviousRootBytes != 0));
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
			TEXT("Oversized: scheduler root exceeds its original Input limit") : TEXT("CapacityBlocked: scheduler root input");
		return false;
	}
	void* Allocation = FMemory::Malloc(SchedulerAllocationOffset + sizeof(FVoxelTaskScheduler), SchedulerAllocationAlignment);
	::new(Allocation) FSchedulerAllocation{MoveTemp(RootLease)};
	FVoxelTaskScheduler* Candidate = ::new(static_cast<uint8*>(Allocation) + SchedulerAllocationOffset)
		FVoxelTaskScheduler(InTerrainResources, InRuntimeResources, InControlConsumer, RootBytes);
	OutScheduler.Reset(Candidate);
	OutError.Reset();
	return true;
}

FVoxelTaskScheduler::~FVoxelTaskScheduler()
{
	StopAndJoin();
}

void FVoxelTaskScheduler::operator delete(void* InAddress)
{
	if (!InAddress) return;
	void* Allocation = static_cast<uint8*>(InAddress) - SchedulerAllocationOffset;
	FSchedulerAllocation* Header = static_cast<FSchedulerAllocation*>(Allocation);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease = MoveTemp(Header->Lease);
	Header->~FSchedulerAllocation();
	FMemory::Free(Allocation);
	Lease.Reset();
}

bool FVoxelTaskScheduler::PrepareBacking(const uint64 InNewBytes)
{
	if (InNewBytes > MAX_uint64 - BackingBytes)
	{
		BackingAdmission = EVoxelTerrainResourceAdmission::CapacityUnachievable;
		return false;
	}
	if (!ControlConsumer.IsValid() || !Statistics)
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (!bAllowPassive)
		{
			BackingAdmission = EVoxelTerrainResourceAdmission::CapacityBlocked;
			return false;
		}
		BackingBytes += InNewBytes;
		BackingAdmission = EVoxelTerrainResourceAdmission::Granted;
		return true;
#else
		BackingAdmission = EVoxelTerrainResourceAdmission::CapacityBlocked;
		return false;
#endif
	}
	const uint64 Peak = BackingBytes + InNewBytes;
	if (RequiredAdmissionInputBytes > MAX_uint64 - RootInputBytes ||
		RequiredAdmissionInputBytes + RootInputBytes > MAX_uint64 - (IdleBindingLease ? IdleBindingLease->Bytes() : 0) ||
		RequiredAdmissionLeaseCount > MAX_int32 - int32(RootInputBytes != 0) - int32(IdleBindingLease.IsValid()))
	{
		BackingAdmission = EVoxelTerrainResourceAdmission::CapacityUnachievable;
		return false;
	}
	const uint64 Required = RootInputBytes + RequiredAdmissionInputBytes + (IdleBindingLease ? IdleBindingLease->Bytes() : 0);
	const int32 RequiredLeases = int32(RootInputBytes != 0) + RequiredAdmissionLeaseCount + int32(IdleBindingLease.IsValid());
	BackingAdmission = BackingLease ? BackingLease->TryResize(Peak, Required, RequiredLeases) :
		TerrainResources->TryAcquire(ControlConsumer, EVoxelTerrainResourcePool::Input, Peak,
			BackingLease, 0, Required, RequiredLeases);
	if (BackingAdmission != EVoxelTerrainResourceAdmission::Granted) return false;
	BackingBytes = Peak;
	return true;
}

void FVoxelTaskScheduler::SettleBacking(const uint64 InOldBytes, const uint64 InReservedBytes, const uint64 InActualBytes)
{
	check(InActualBytes <= InReservedBytes && InOldBytes <= BackingBytes - InReservedBytes);
	BackingBytes = BackingBytes - InOldBytes - InReservedBytes + InActualBytes;
	if (BackingLease) verify(BackingLease->Resize(BackingBytes));
}

bool FVoxelTaskScheduler::PrepareAdmission(const FVoxelTaskKey& InKey)
{
	if (InKey.Kind <= EVoxelTaskKind::None || InKey.Kind > EVoxelTaskKind::BuildFineShard)
	{
		BackingAdmission = EVoxelTerrainResourceAdmission::InvalidRequest;
		return false;
	}
	if (AdmissionAttempts.Contains(InKey)) return true;
	if (AdmissionAttempts.Num() == MAX_int32 || NextSequence == MAX_uint64)
	{
		BackingAdmission = EVoxelTerrainResourceAdmission::CapacityUnachievable;
		return false;
	}
	return ReserveSet<TPair<FVoxelTaskKey, FAdmissionAttempt>>(AdmissionAttempts, AdmissionAttempts.Num() + 1);
}

bool FVoxelTaskScheduler::PrepareQueues(const int32 InAdditionalTasks)
{
	const int64 Total = int64(Pending.Num()) + Running.Num() + AwaitingApply.Num() + InAdditionalTasks;
	const int64 CanceledTotal = Total + Canceled.Num();
	const int64 Notifications = Total + SectionIdleNotifications.Num();
	if (Total > MAX_int32 || CanceledTotal > MAX_int32 || Notifications > MAX_int32)
	{
		BackingAdmission = EVoxelTerrainResourceAdmission::CapacityUnachievable;
		return false;
	}
	const int32 Capacity = int32(Total);
	const int32 RunningCapacity = FMath::Min(Capacity, Budget.MaxConcurrentTasks);
	return ReserveArray(Pending, Capacity) && ReserveArray(Running, RunningCapacity) &&
		ReserveArray(AwaitingApply, Capacity) && ReserveArray(Canceled, int32(CanceledTotal)) && ReserveArray(WorkerCandidates, Capacity) &&
		ReserveArray(CompletedCandidates, Capacity) && ReserveArray(DisplacedIndices, Pending.Num()) &&
		ReserveArray(SectionIdleNotifications, int32(Notifications)) &&
		ReserveSet<FVoxelTaskKey>(ActiveKeys, Capacity) &&
		ReserveSet<TPair<FIntVector, int32>>(SectionTaskCounts, Capacity);
}

FVoxelTaskScheduler::FAdmissionAttempt& FVoxelTaskScheduler::FindOrAddAdmission(const FVoxelTaskKey& InKey)
{
	if (auto* Existing = AdmissionAttempts.Find(InKey))
	{
		check(Existing->Sequence != 0);
		return *Existing;
	}
	check(NextSequence != MAX_uint64);
	auto& Attempt = AdmissionAttempts.Add(InKey);
	Attempt.FirstRequested = FPlatformTime::Seconds();
	Attempt.Sequence = ++NextSequence;
	Attempt.Previous = AdmissionTail;
	if (AdmissionTail.Kind != EVoxelTaskKind::None)
	{
		AdmissionAttempts.FindChecked(AdmissionTail).Next = InKey;
	}
	else
	{
		AdmissionHead = InKey;
	}
	AdmissionTail = InKey;
	return Attempt;
}

void FVoxelTaskScheduler::UnlinkAdmission(const FVoxelTaskKey& InKey, const FAdmissionAttempt& InAttempt)
{
	if (InAttempt.Previous.Kind != EVoxelTaskKind::None)
	{
		AdmissionAttempts.FindChecked(InAttempt.Previous).Next = InAttempt.Next;
	}
	else
	{
		AdmissionHead = InAttempt.Next;
	}
	if (InAttempt.Next.Kind != EVoxelTaskKind::None)
	{
		AdmissionAttempts.FindChecked(InAttempt.Next).Previous = InAttempt.Previous;
	}
	else
	{
		AdmissionTail = InAttempt.Previous;
	}
	for (FCancellationCursor* Cursor = CancellationCursor; Cursor; Cursor = Cursor->Previous)
	{
		if (Cursor->Next == InKey)
		{
			Cursor->Next = InAttempt.Next;
		}
	}
}

void FVoxelTaskScheduler::RemoveAdmission(const FVoxelTaskKey& InKey)
{
	if (const auto* Attempt = AdmissionAttempts.Find(InKey))
	{
		UnlinkAdmission(InKey, *Attempt);
		AdmissionAttempts.Remove(InKey);
	}
}

void FVoxelTaskScheduler::ClearAdmissions()
{
	for (FCancellationCursor* Cursor = CancellationCursor; Cursor; Cursor = Cursor->Previous)
	{
		Cursor->Next = {};
	}
	AdmissionHead = {};
	AdmissionTail = {};
	AdmissionAttempts.Empty();
}

void FVoxelTaskScheduler::FreeBacking()
{
	Pending.Empty();
	Running.Empty();
	AwaitingApply.Empty();
	Canceled.Empty();
	FMemory::Memzero(OutstandingCompletionsByBand, sizeof(OutstandingCompletionsByBand));
	WorkerCandidates.Empty();
	CompletedCandidates.Empty();
	DisplacedIndices.Empty();
	SectionIdleNotifications.Empty();
	ActiveKeys.Empty();
	SectionTaskCounts.Empty();
	ClearAdmissions();
	SectionIdleCallback = nullptr;
	IdleBindingLease.Reset();
	BackingBytes = 0;
	BackingLease.Reset();
}

void FVoxelTaskScheduler::FlushSectionIdleNotifications()
{
	if (EnqueueBatchDepth > 0)
	{
		bBatchPumpRequested |= !SectionIdleNotifications.IsEmpty();
		return;
	}
	if (bFlushingIdle || bStopped) return;
	TGuardValue<bool> NotifyGuard(bFlushingIdle, true);
	while (!SectionIdleNotifications.IsEmpty())
	{
		const FIntVector Section = SectionIdleNotifications.Pop(EAllowShrinking::No);
		if (SectionTaskCounts.Contains(Section) || !SectionIdleCallback) continue;
		const uint64 Generation = IdleBindingGeneration;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CallbackLease = IdleBindingLease;
		TFunction<void(const FIntVector&)> Callback = MoveTemp(SectionIdleCallback);
		Callback(Section);
		if (!bStopped && IdleBindingGeneration == Generation) SectionIdleCallback = MoveTemp(Callback);
	}
}

void FVoxelTaskScheduler::RefreshBlockReasons()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TaskRefreshBlockReasons);
	const uint64 LastInitialSequence = NextSequence;
	BlockRefreshSequence = LastInitialSequence;
	uint64 VisitedSequence = 0;
	const auto SortPending = [this]
	{
		Pending.Sort([](const FVoxelTaskRequest& Left, const FVoxelTaskRequest& Right)
		{
			return Left.Sequence < Right.Sequence;
		});
	};
	SortPending();
	int32 Index = 0;
	while (Index < Pending.Num())
	{
		if (Pending[Index].Sequence > LastInitialSequence) break;
		const FVoxelTaskKey Key{Pending[Index].Kind, Pending[Index].Stamp};
		VisitedSequence = Pending[Index].Sequence;
		const uint64 QueueVersion = QueueAdmissionVersion;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CallbackLease = Pending[Index].BlockBindingLease;
		TFunction<EVoxelTaskBlockReason()> Callback = MoveTemp(Pending[Index].GetBlockReason);
		const EVoxelTaskBlockReason Reason = Callback ? Callback() : EVoxelTaskBlockReason::None;
		if (bStopped) return;
		if (QueueAdmissionVersion == QueueVersion)
		{
			Pending[Index].GetBlockReason = MoveTemp(Callback);
			Pending[Index].Blocked = Reason;
			++Index;
			continue;
		}
		if (FVoxelTaskRequest* Original = Pending.FindByPredicate([&Key, VisitedSequence](const FVoxelTaskRequest& Request)
			{ return Request.Sequence == VisitedSequence && Request.Kind == Key.Kind && Request.Stamp == Key.Stamp; }))
		{
			Original->GetBlockReason = MoveTemp(Callback);
			Original->Blocked = Reason;
		}
		// 回调可取消、替换或重入接纳；只重排剩余身份，本次新任务仍留给下一轮。
		SortPending();
		Index = 0;
		while (Index < Pending.Num() && Pending[Index].Sequence <= VisitedSequence) ++Index;
	}
}

FVoxelGenerationConsumerKey FVoxelTaskScheduler::ResolveNativeConsumer(const FVoxelTaskRequest& InRequest) const
{
	if (InRequest.GenerationConsumer.IsValid()) return InRequest.GenerationConsumer;
	// 非生成控制任务沿用 Scheduler 的原空间键，只以已冻结 Sequence 区分尝试。
	FVoxelGenerationConsumerKey Consumer = ControlConsumer;
	Consumer.RequestSerial = InRequest.Sequence;
	return Consumer;
}

EVoxelTerrainResourceAdmission FVoxelTaskScheduler::ReserveNativeExecution(FVoxelTaskRequest& InRequest,
	EVoxelTaskBlockReason& OutBlocked)
{
	OutBlocked = EVoxelTaskBlockReason::InputMemory;
	if (!ControlConsumer.IsValid())
	{
		return EVoxelTerrainResourceAdmission::Granted;
	}
	check(!InRequest.ExecutionReservation);
	if (InRequest.GetBindingBytes() > MAX_uint64 - InRequest.GetRequiredBindingInputBytes() ||
		InRequest.GetBindingLeaseCount() > MAX_int32 - InRequest.GetRequiredBindingInputLeaseCount())
	{
		return EVoxelTerrainResourceAdmission::CapacityUnachievable;
	}
	const uint64 CallbackInputs = InRequest.GetBindingBytes() + InRequest.GetRequiredBindingInputBytes();
	const int32 CallbackLeases = InRequest.GetBindingLeaseCount() + InRequest.GetRequiredBindingInputLeaseCount();
	const uint64 SlotBytes = VoxelBoundedAllocation::SharedBytes<FVoxelTaskExecutionReservation>();
	const uint64 ControlInputs = RootInputBytes + BackingBytes + (IdleBindingLease ? IdleBindingLease->Bytes() : 0);
	const int32 BackingHandles = int32(RootInputBytes != 0) + int32(BackingLease.IsValid()) + int32(IdleBindingLease.IsValid());
	if (CallbackInputs > MAX_uint64 - ControlInputs || CallbackInputs + ControlInputs > MAX_uint64 - SlotBytes ||
		CallbackLeases > MAX_int32 - BackingHandles - 1)
	{
		return EVoxelTerrainResourceAdmission::CapacityUnachievable;
	}
	const uint64 RequiredInputs = ControlInputs + CallbackInputs;
	const int32 RequiredLeases = BackingHandles + CallbackLeases;
	using FEngineTask = UE::Tasks::Private::TExecutableTask<FTaskBody>;
	static_assert(sizeof(FEngineTask) > UE::Tasks::Private::SmallTaskSize, "Scheduler task requires direct native allocation accounting");
	const uint64 ErrorBytes = VoxelGenerationAllocation::Private::ArrayReserveBytes<TCHAR, FDefaultAllocator>(UE_ARRAY_COUNT(TaskBudgetError));
	using FQueuedTerrainWork = FVoxelTaskExecutionReservation::FQueuedTerrainWork;
	const bool bUseDedicatedWorker = RootInputBytes != 0 && GetSchedulerAllocation(*this).TerrainWorkers && IsDedicatedTerrainWork(InRequest);
	const uint64 TaskBytes = bUseDedicatedWorker ?
		FMemory::QuantizeSize(sizeof(FQueuedTerrainWork), alignof(FQueuedTerrainWork)) +
			Align(sizeof(UE::Tasks::Private::FTaskEventBase), PLATFORM_CACHE_LINE_SIZE) :
		FMemory::QuantizeSize(sizeof(FEngineTask), alignof(FEngineTask));
	const uint64 NativeBytes = TaskBytes + ErrorBytes;
	const auto Consumer = ResolveNativeConsumer(InRequest);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> NativeLease;
	auto Admission = TerrainResources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input,
		SlotBytes, MetadataLease, 0, RequiredInputs, RequiredLeases);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		return Admission;
	}
	OutBlocked = EVoxelTaskBlockReason::Memory;
	Admission = TerrainResources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Working,
		NativeBytes, NativeLease, 0, RequiredInputs + MetadataLease->Bytes(), RequiredLeases + 1);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		return Admission;
	}
	// 所有租约先授予，才构造唯一 Slot 与错误缓冲；未接纳不取消任何旧请求。
	auto Reservation = MakeShared<FVoxelTaskExecutionReservation, ESPMode::ThreadSafe>();
	Reservation->MetadataLease = MoveTemp(MetadataLease);
	Reservation->NativeLease = MoveTemp(NativeLease);
	Reservation->Consumer = Consumer;
	Reservation->ErrorBytes = ErrorBytes;
	Reservation->bUseDedicatedWorker = bUseDedicatedWorker;
	Reservation->Slot.SlotLease = Reservation->MetadataLease;
	Reservation->Slot.BudgetErrorLease = Reservation->NativeLease;
	Reservation->Slot.BudgetError.GetCharArray().Reserve(UE_ARRAY_COUNT(TaskBudgetError));
	Reservation->Slot.BudgetError.GetCharArray().Append(TaskBudgetError, UE_ARRAY_COUNT(TaskBudgetError));
	InRequest.ExecutionReservation = MoveTemp(Reservation);
	OutBlocked = EVoxelTaskBlockReason::None;
	return EVoxelTerrainResourceAdmission::Granted;
}

bool FVoxelTaskScheduler::ObserveDemand(const EVoxelTaskKind InKind, const FVoxelTaskStamp& InStamp,
	const EVoxelTaskBlockReason InReason, const uint64 InInputBytes, const uint64 InResultBytes)
{
	check(IsInGameThread());
	if (ControlConsumer.IsValid() && !bAllowPassive && InStamp.WorldEpoch != ControlConsumer.WorldEpoch) return false;
	if (bStopped || !PrepareAdmission({InKind, InStamp})) return false;
	auto& Attempt = FindOrAddAdmission({InKind, InStamp});
	Attempt.Blocked = InReason;
	Attempt.InputBytes = InInputBytes;
	Attempt.ResultBytes = InResultBytes;
	return true;
}

bool FVoxelTaskScheduler::IsTerminal(const FVoxelTaskKey& InKey) const
{
	const auto* Attempt = AdmissionAttempts.Find(InKey);
	return Attempt && (Attempt->Blocked == EVoxelTaskBlockReason::Oversized ||
		Attempt->Blocked == EVoxelTaskBlockReason::TerminalFailure);
}

uint64 FVoxelTaskScheduler::GetQueueAdmissionVersion() const
{
	check(IsInGameThread());
	return QueueAdmissionVersion;
}

void FVoxelTaskScheduler::ChangedQueueAdmission()
{
	bInitialPlanSpareCapacity.Store(false);
	checkf(QueueAdmissionVersion != MAX_uint64, TEXT("Voxel task queue admission version exhausted"));
	++QueueAdmissionVersion;
}

EVoxelTaskBlockReason FVoxelTaskScheduler::SelectPendingDisplacements(const FVoxelTaskRequest& InRequest, int32* OutPendingLimit)
{
	const FVoxelTerrainServicePriority IncomingPriority = ResolveServicePriority(InRequest);
	if (!HasCompletionCapacity(IncomingPriority.Band))
	{
		++Diagnostics.CapacityDeferrals;
		return EVoxelTaskBlockReason::PendingCapacity;
	}

	const int32 Lane = TerrainLane(InRequest);
	constexpr int32 LaneCount = static_cast<int32>(EVoxelTaskServiceLane::Count);
	constexpr int32 ServiceBandCount = int32(EVoxelTerrainServiceBand::Count) - int32(EVoxelTerrainServiceBand::P0);
	const int32 ReservedPerLane = Budget.MaxPendingTasks >= LaneCount - 1 ? 1 : 0;
	const int32 SharedPendingBudget = Budget.MaxPendingTasks - (LaneCount - 2) * ReservedPerLane;
	const int32 BandIndex = int32(IncomingPriority.Band) - int32(EVoxelTerrainServiceBand::P0);
	// 全局种类保留名额从共享容量中扣除，其余容量按服务带独立接纳。
	const bool bPartitionPending = SharedPendingBudget >= ServiceBandCount;
	int32 BandPendingLimit = SharedPendingBudget / ServiceBandCount + int32(BandIndex < SharedPendingBudget % ServiceBandCount);
	const int32 ReservedPerBandLane = BandPendingLimit >= LaneCount - 1 ? 1 : 0;
	int32 PendingInBand = 0;
	int32 BandLaneCounts[LaneCount] = {};
	int32 Counts[LaneCount] = {};
	int32 CoarseCounts[LaneCount] = {};
	int32 PendingCoarseTerrainTasks = 0;
	for (const FVoxelTaskRequest& Existing : Pending)
	{
		const int32 ExistingLane = TerrainLane(Existing);
		++Counts[ExistingLane];
		if (bPartitionPending && ResolveServicePriority(Existing).Band == IncomingPriority.Band)
		{
			++PendingInBand;
			++BandLaneCounts[ExistingLane];
		}
		if (Existing.WorkClass != EVoxelWorkClass::Critical &&
			(IsCoarseTerrainKind(Existing.Kind) || IsRepresentationDataKind(Existing.Kind)))
		{
			++PendingCoarseTerrainTasks;
			++CoarseCounts[ExistingLane];
		}
	}
	if (bPartitionPending)
	{
		for (const FRunning& Task : Running)
		{
			const FVoxelTaskRequest& Request = Task.Slot->Request;
			if (Request.bResumable && ResolveServicePriority(Request).Band == IncomingPriority.Band)
			{
				// 续算退休可直接回到待执行队列，接纳阶段预留它原有的位置。
				++PendingInBand;
				++BandLaneCounts[TerrainLane(Request)];
			}
		}
		for (int32 Index = 1; Index < LaneCount - 1; ++Index)
			if (Index != Lane) BandPendingLimit -= FMath::Max(0, ReservedPerBandLane - BandLaneCounts[Index]);
		if (PendingInBand >= BandPendingLimit)
		{
			++Diagnostics.CapacityDeferrals;
			return EVoxelTaskBlockReason::PendingCapacity;
		}
	}
	if ((IsCoarseTerrainKind(InRequest.Kind) || IsRepresentationDataKind(InRequest.Kind)) && InRequest.WorkClass != EVoxelWorkClass::Critical)
	{
		constexpr EVoxelTaskServiceLane CoarseLanes[] = {
			EVoxelTaskServiceLane::SurfaceData, EVoxelTaskServiceLane::MacroData,
			EVoxelTaskServiceLane::SurfaceMesh, EVoxelTaskServiceLane::MacroMesh};
		const int32 ReservedPerCoarseLane = Budget.MaxPendingCoarseTerrainTasks >= UE_ARRAY_COUNT(CoarseLanes) ? 1 : 0;
		int32 CoarseLimit = Budget.MaxPendingCoarseTerrainTasks;
		for (const auto CoarseLane : CoarseLanes)
		{
			const int32 Index = static_cast<int32>(CoarseLane);
			if (Index != Lane) CoarseLimit -= FMath::Max(0, ReservedPerCoarseLane - CoarseCounts[Index]);
		}
		if (PendingCoarseTerrainTasks >= CoarseLimit)
		{
			return EVoxelTaskBlockReason::PendingCapacity;
		}
	}

	const bool bBackground = IsBackgroundTerrainWork(InRequest.Kind, InRequest.WorkClass, InRequest.TerrainStage);
	int32 PendingLimit = Budget.MaxPendingTasks;
	for (int32 Index = 1; Index < LaneCount - 1; ++Index)
		if (Index != Lane) PendingLimit -= FMath::Max(0, ReservedPerLane - Counts[Index]);
	if (OutPendingLimit)
	{
		*OutPendingLimit = PendingLimit;
	}
	DisplacedIndices.Reset();
	uint64 RemainingInput = QueuedInputBytes + RunningContinuationInputBytes;
	const double AdmissionNow = FPlatformTime::Seconds();
	const bool bUrgent = FVoxelTerrainWorkSelection::IsNear(IncomingPriority.Band) ||
		InRequest.WorkClass == EVoxelWorkClass::Critical || InRequest.WorkClass == EVoxelWorkClass::Interactive ||
		InRequest.WorkClass == EVoxelWorkClass::Warmup || InRequest.Kind == EVoxelTaskKind::BuildCollision ||
		InRequest.Kind == EVoxelTaskKind::BuildNavigation;
	const auto HasAgePriority = [AdmissionNow](const FVoxelTaskRequest& First, const FVoxelTaskRequest& Second)
	{
		return AdmissionNow - First.QueuedAt >= 0.5 && First.Sequence < Second.Sequence &&
			Second.WorkClass != EVoxelWorkClass::Critical;
	};
	while (Pending.Num() - DisplacedIndices.Num() >= PendingLimit ||
		RemainingInput > Budget.MaxInputBytes ||
		InRequest.InputBytes > Budget.MaxInputBytes - FMath::Min(RemainingInput, Budget.MaxInputBytes))
	{
		int32 Worst = INDEX_NONE;
		for (int32 Index = 0; Index < Pending.Num(); ++Index)
		{
			if (DisplacedIndices.Contains(Index)) continue;
			const FVoxelTaskRequest& Existing = Pending[Index];
			const EVoxelTerrainServiceBand ExistingBand = ResolveServicePriority(Existing).Band;
			// 接纳与执行使用同一服务带顺序。年龄与种类只在同带内影响替换。
			if (IncomingPriority.Band > ExistingBand)
			{
				continue;
			}
			const int32 ExistingLane = TerrainLane(Existing);
			const int32 Reserve = ExistingLane == static_cast<int32>(EVoxelTaskServiceLane::Other) ? 0 : ReservedPerLane;
			if (ExistingLane != INDEX_NONE && ExistingLane != Lane && Counts[ExistingLane] <= Reserve)
				continue;
			if (IncomingPriority.Band == ExistingBand)
			{
				// 精确请求与碰撞、以及同带的规划请求各自保留稳定排队。
				const bool bStableExact = UsesStableExactAdmission(InRequest.Kind) && UsesStableExactAdmission(Existing.Kind);
				const bool bStablePlan = InRequest.Kind == EVoxelTaskKind::BuildGenerationPlan &&
					Existing.Kind == EVoxelTaskKind::BuildGenerationPlan;
				if (bStableExact || bStablePlan || (!bUrgent && (IsRepresentationDataKind(Existing.Kind) ||
					(Existing.bResumable && Existing.AccumulatedExecuteMilliseconds > 0.0))))
				{
					continue;
				}
				const bool bExistingBackground = IsBackgroundTerrainWork(Existing.Kind, Existing.WorkClass, Existing.TerrainStage);
				const bool bMayReplace = (!bBackground && bExistingBackground) ||
					(bBackground == bExistingBackground && ((IsHigherPriority(InRequest, Existing) && !HasAgePriority(Existing, InRequest)) ||
						HasAgePriority(InRequest, Existing) || (Counts[Lane] == 0 && Counts[ExistingLane] > Reserve)));
				if (!bMayReplace) continue;
			}
			if (Worst == INDEX_NONE || IsHigherPriority(Pending[Worst], Existing)) Worst = Index;
		}
		if (Worst == INDEX_NONE)
		{
			++Diagnostics.CapacityDeferrals;
			return RemainingInput > Budget.MaxInputBytes ||
				InRequest.InputBytes > Budget.MaxInputBytes - FMath::Min(RemainingInput, Budget.MaxInputBytes)
				? EVoxelTaskBlockReason::InputMemory : EVoxelTaskBlockReason::PendingCapacity;
		}
		DisplacedIndices.Add(Worst);
		RemainingInput -= Pending[Worst].InputBytes;
		const int32 ExistingLane = TerrainLane(Pending[Worst]);
		if (ExistingLane != INDEX_NONE) --Counts[ExistingLane];
	}
	return EVoxelTaskBlockReason::None;
}

bool FVoxelTaskScheduler::CanEnqueue(FVoxelTaskRequest& InRequest)
{
	check(IsInGameThread());
	if (bStopped || InRequest.Kind == EVoxelTaskKind::None || InRequest.WorkClass == EVoxelWorkClass::None ||
		(ControlConsumer.IsValid() && !bAllowPassive && InRequest.Stamp.WorldEpoch != ControlConsumer.WorldEpoch) ||
		!PrepareAdmission({InRequest.Kind, InRequest.Stamp}))
	{
		return false;
	}
	auto& Attempt = FindOrAddAdmission({InRequest.Kind, InRequest.Stamp});
	InRequest.QueuedAt = Attempt.FirstRequested;
	InRequest.Sequence = Attempt.Sequence;
	if (InRequest.ReservedBytes > Budget.MaxReservedBytes || InRequest.InputBytes > Budget.MaxInputBytes)
	{
		Attempt.Blocked = EVoxelTaskBlockReason::Oversized;
		return false;
	}
	if (!PrepareQueues(1))
	{
		Attempt.Blocked = BackingAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
			EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory;
		return false;
	}
	const EVoxelTaskBlockReason QueueBlock = SelectPendingDisplacements(InRequest);
	if (QueueBlock != EVoxelTaskBlockReason::None)
	{
		Attempt.Blocked = QueueBlock;
	}
	return QueueBlock == EVoxelTaskBlockReason::None;
}

bool FVoxelTaskScheduler::HasCompletionCapacity(const EVoxelTerrainServiceBand InBand) const
{
	check(IsInGameThread());
	return InBand > EVoxelTerrainServiceBand::None && InBand < EVoxelTerrainServiceBand::Count &&
		OutstandingCompletionsByBand[int32(InBand)] < CompletionCapacityPerBand(Budget);
}

bool FVoxelTaskScheduler::Enqueue(FVoxelTaskRequest&& InRequest)
{
	check(IsInGameThread());
	const FVoxelTaskKey AttemptKey{InRequest.Kind, InRequest.Stamp};
	const bool bOriginalBinding = InRequest.BindingResources.Get() == &TerrainResources.Get();
	if (bOriginalBinding && (InRequest.GetBindingBytes() > MAX_uint64 - InRequest.GetRequiredBindingInputBytes() ||
		InRequest.GetBindingLeaseCount() > MAX_int32 - InRequest.GetRequiredBindingInputLeaseCount()))
	{
		InRequest.Blocked = EVoxelTaskBlockReason::Oversized;
		return false;
	}
	const uint64 CallbackInputs = bOriginalBinding ? InRequest.GetBindingBytes() + InRequest.GetRequiredBindingInputBytes() : 0;
	const int32 CallbackLeases = bOriginalBinding ? InRequest.GetBindingLeaseCount() + InRequest.GetRequiredBindingInputLeaseCount() : 0;
	{
		TGuardValue<uint64> InputGuard(RequiredAdmissionInputBytes, CallbackInputs);
		TGuardValue<int32> CountGuard(RequiredAdmissionLeaseCount, CallbackLeases);
		if (bStopped || !PrepareAdmission(AttemptKey))
		{
			InRequest.Blocked = bStopped || BackingAdmission == EVoxelTerrainResourceAdmission::InvalidRequest ?
				EVoxelTaskBlockReason::TerminalFailure : BackingAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
				EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory;
			return false;
		}
	}
	FAdmissionAttempt& Attempt = FindOrAddAdmission(AttemptKey);
	Attempt.InputBytes = InRequest.InputBytes;
	Attempt.ResultBytes = InRequest.ReservedBytes;
	Attempt.Blocked = EVoxelTaskBlockReason::None;
	InRequest.QueuedAt = Attempt.FirstRequested;
	InRequest.Sequence = Attempt.Sequence;
	const auto Reject = [&Attempt, &InRequest](const EVoxelTaskBlockReason Reason)
	{
		Attempt.Blocked = Reason;
		InRequest.Blocked = Reason;
		++Attempt.Rejections;
		return false;
	};

	if (InRequest.ReservedBytes > Budget.MaxReservedBytes || InRequest.InputBytes > Budget.MaxInputBytes)
	{
		++Diagnostics.OversizedRequests;
		const double Now = FPlatformTime::Seconds();
		if (Now - LastBudgetWarning >= 5.0)
		{
			LastBudgetWarning = Now;
			UE_LOG(LogTemp, Warning, TEXT("Voxel task exceeds budget: kind=%d input=%llu/%llu reserved=%llu/%llu"),
				static_cast<int32>(InRequest.Kind), InRequest.InputBytes, Budget.MaxInputBytes,
				InRequest.ReservedBytes, Budget.MaxReservedBytes);
		}
	}
	if (bStopped ||
		!InRequest.Execute ||
		(InRequest.GenerationConsumer.Kind != EVoxelGenerationConsumerKind::None &&
			(!InRequest.GenerationConsumer.IsValid() || InRequest.GenerationConsumer.WorldEpoch != InRequest.Stamp.WorldEpoch ||
			InRequest.GenerationConsumer.OwnerId != InRequest.Stamp.OwnerId ||
			InRequest.GenerationConsumer.OwnerIncarnation != InRequest.Stamp.OwnerIncarnation)) ||
		InRequest.Kind == EVoxelTaskKind::None ||
		InRequest.WorkClass == EVoxelWorkClass::None ||
		!FMath::IsFinite(InRequest.DistanceScore) ||
		InRequest.DistanceScore < 0.0 ||
		!FMath::IsFinite(InRequest.ForwardScore) ||
		static_cast<uint8>(InRequest.ServiceBand) >= static_cast<uint8>(EVoxelTerrainServiceBand::Count) ||
		(InRequest.ReservedBytes == 0 && (InRequest.Kind != EVoxelTaskKind::BuildGenerationPlan || !InRequest.GenerationConsumer.IsValid())) ||
		InRequest.ReservedBytes > Budget.MaxReservedBytes ||
		InRequest.InputBytes > Budget.MaxInputBytes)
	{
		return Reject(InRequest.ReservedBytes > Budget.MaxReservedBytes || InRequest.InputBytes > Budget.MaxInputBytes
			? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::TerminalFailure);
	}
	if (ControlConsumer.IsValid() && !bAllowPassive &&
		(InRequest.Stamp.WorldEpoch != ControlConsumer.WorldEpoch || !InRequest.bExecuteBound ||
			(InRequest.Apply && !InRequest.bApplyBound) || (InRequest.GetBlockReason && !InRequest.bBlockBound) ||
			InRequest.BindingResources.Get() != &TerrainResources.Get() ||
			InRequest.BindingConsumer != (InRequest.GenerationConsumer.IsValid() ? InRequest.GenerationConsumer : ControlConsumer)))
	{
		return Reject(EVoxelTaskBlockReason::TerminalFailure);
	}

	if (Has(InRequest.Stamp, InRequest.Kind))
	{
		++Diagnostics.DuplicateRequests;
		return Reject(EVoxelTaskBlockReason::Dependency);
	}

	// 先完整验证替换集合，再取消旧请求，内存不足不能导致部分取消后仍然拒绝新请求。
	{
		TGuardValue<uint64> InputGuard(RequiredAdmissionInputBytes, CallbackInputs);
		TGuardValue<int32> CountGuard(RequiredAdmissionLeaseCount, CallbackLeases);
		if (!PrepareQueues(1))
		{
			return Reject(BackingAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
				EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
		}
	}
	int32 PendingLimit = 0;
	const EVoxelTaskBlockReason QueueBlock = SelectPendingDisplacements(InRequest, &PendingLimit);
	if (QueueBlock != EVoxelTaskBlockReason::None)
	{
		return Reject(QueueBlock);
	}
	const double AdmissionNow = FPlatformTime::Seconds();
	EVoxelTaskBlockReason NativeBlocked;
	const auto NativeAdmission = ReserveNativeExecution(InRequest, NativeBlocked);
	if (NativeAdmission != EVoxelTerrainResourceAdmission::Granted)
	{
		return Reject(NativeAdmission == EVoxelTerrainResourceAdmission::InvalidRequest ?
			EVoxelTaskBlockReason::TerminalFailure : NativeAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
			EVoxelTaskBlockReason::Oversized : NativeBlocked);
	}
	DisplacedIndices.Sort([](const int32 A, const int32 B) { return A > B; });
	for (const int32 Index : DisplacedIndices)
	{
		FVoxelTaskRequest Displaced = MoveTemp(Pending[Index]);
		++Diagnostics.PendingDisplacements;
		Diagnostics.ResumedPendingDisplacements += Displaced.AccumulatedExecuteMilliseconds > 0.0 ? 1 : 0;
		Diagnostics.DisplacedExecuteMilliseconds += Displaced.AccumulatedExecuteMilliseconds;
		if (Diagnostics.PendingDisplacements <= 8 || Diagnostics.PendingDisplacements % 1024 == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel task pending displacement: count=%llu kind=%d token=%llu incomingKind=%d incomingToken=%llu executeMs=%.3f pending=%d limit=%d input=%llu incomingInput=%llu"),
				Diagnostics.PendingDisplacements, int32(Displaced.Kind), Displaced.Stamp.Token,
				int32(InRequest.Kind), InRequest.Stamp.Token, Displaced.AccumulatedExecuteMilliseconds,
				Pending.Num(), PendingLimit, QueuedInputBytes + RunningContinuationInputBytes, InRequest.InputBytes);
			for (const FVoxelTaskRequest* Request : {&Displaced, &InRequest})
			{
				const auto Priority = ResolveServicePriority(*Request);
				UE_LOG(LogTemp, Display, TEXT("Voxel displacement priority: incoming=%d token=%llu sequence=%llu class=%d band=%d distance=%.3f forward=%.3f source=%s queuedAge=%.3f runnableAge=%.3f blocked=%u resumable=%d executeMs=%.3f running=%d awaitingApply=%d"),
					Request == &InRequest, Request->Stamp.Token, Request->Sequence, int32(Request->WorkClass), int32(Priority.Band),
					Priority.DistanceCells, Priority.ForwardScore, *Priority.SourceStableKey.ToString(),
					AdmissionNow - Request->QueuedAt, Request->FirstRunnableSeconds < 0.0 ? -1.0 : AdmissionNow - Request->FirstRunnableSeconds, uint32(Request->Blocked),
					Request->bResumable, Request->AccumulatedExecuteMilliseconds, Running.Num(), AwaitingApply.Num());
			}
		}
		Pending.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		ChangedQueueAdmission();
		QueuedInputBytes -= Displaced.InputBytes;
		const FVoxelTaskKey DisplacedKey{Displaced.Kind, Displaced.Stamp};
		RemoveActive(Displaced.Stamp, Displaced.Kind, Displaced.WorkClass, false);
		AdmissionAttempts.FindChecked(DisplacedKey).Blocked = EVoxelTaskBlockReason::PendingCapacity;
		QueueCanceled(MoveTemp(Displaced), EVoxelTaskBlockReason::None, true);
	}

	AdmissionAttempts.FindChecked(AttemptKey).Blocked = EVoxelTaskBlockReason::None;
	QueuedInputBytes +=
		InRequest.InputBytes;

	AddActive(
		InRequest.Stamp,
		InRequest.Kind,
		InRequest.WorkClass);

	check(Pending.Num() < Pending.Max());
	Pending.Add(
		MoveTemp(InRequest));
	ChangedQueueAdmission();

	Pump();
	FlushSectionIdleNotifications();
	return true;
}

TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> FVoxelTaskScheduler::GetTerrainResources() const
{
	return TerrainResources;
}

bool FVoxelTaskScheduler::InitializeStatistics(const uint64 InWorldEpoch)
{
	check(IsInGameThread());
	if (Statistics || !InWorldEpoch || BackingBytes) return false;
	const auto Consumer = FVoxelGenerationConsumerKey::Section(InWorldEpoch, StatisticsOwnerId, 1, FIntVector::ZeroValue, 1);
	if (ControlConsumer.IsValid() && ControlConsumer != Consumer) return false;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Metadata;
	if (!RuntimeResources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<FVoxelTerrainStatistics>(), Metadata)) return false;
	auto Candidate = VoxelBoundedAllocation::MakeWorkerShared<FVoxelTerrainStatistics>(Metadata);
	if (!Candidate->Initialize(RuntimeResources, Consumer)) return false;
	StatisticsWorldEpoch = InWorldEpoch;
	StatisticsRootInputBytes = Metadata->Bytes();
	const auto SelectionConsumer = FVoxelGenerationConsumerKey::Section(InWorldEpoch, StatisticsOwnerId, 1, {}, 1);
	ControlConsumer = SelectionConsumer;
	WorkerSelection.BindResources(TerrainResources, SelectionConsumer);
	CompletedSelection.BindResources(TerrainResources, SelectionConsumer);
	Statistics = MoveTemp(Candidate);
	return true;
}

TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> FVoxelTaskScheduler::GetRuntimeResources() const
{
	return RuntimeResources;
}

void FVoxelTaskScheduler::VisitPriorityStates(TFunctionRef<void(FVoxelTaskRequest&)> InUpdate)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TaskVisitPriorityStates);
	const uint64 LastInitialSequence = NextSequence;
	uint64 VisitedSequence = 0;
	int32 Cursors[3] = {};
	const auto SortQueues = [this, &Cursors, &VisitedSequence]
	{
		const auto BySequence = [](const auto& Left, const auto& Right) { return Left.Sequence < Right.Sequence; };
		Pending.Sort(BySequence);
		Running.Sort(BySequence);
		AwaitingApply.Sort(BySequence);
		const auto Seek = [&VisitedSequence](const auto& Queue)
		{
			int32 Index = 0;
			while (Index < Queue.Num() && Queue[Index].Sequence <= VisitedSequence) ++Index;
			return Index;
		};
		Cursors[0] = Seek(Pending);
		Cursors[1] = Seek(Running);
		Cursors[2] = Seek(AwaitingApply);
	};
	SortQueues();
	while (true)
	{
		FVoxelTaskRequest Identity;
		uint64 Next = MAX_uint64;
		int32 SelectedQueue = INDEX_NONE;
		const auto Capture = [&Identity, &Next, &SelectedQueue, &Cursors, LastInitialSequence](const auto& Queue, const int32 QueueIndex)
		{
			if (Cursors[QueueIndex] >= Queue.Num()) return;
			const auto& Request = Queue[Cursors[QueueIndex]];
			if (Request.Sequence > LastInitialSequence || Request.Sequence >= Next) return;
			Next = Request.Sequence;
			SelectedQueue = QueueIndex;
			Identity.Stamp = Request.Stamp;
			Identity.Kind = Request.Kind;
			Identity.WorkClass = Request.WorkClass;
			Identity.SourcePriority = Request.SourcePriority;
			Identity.DistanceScore = Request.DistanceScore;
			Identity.ForwardScore = Request.ForwardScore;
			Identity.SourceStableKey = Request.SourceStableKey;
			Identity.ServiceBand = Request.ServiceBand;
			Identity.TerrainStage = Request.TerrainStage;
		};
		Capture(Pending, 0);
		Capture(Running, 1);
		Capture(AwaitingApply, 2);
		if (Next == MAX_uint64) break;
		VisitedSequence = Next;
		const int32 SelectedIndex = Cursors[SelectedQueue]++;
		const uint64 QueueVersion = QueueAdmissionVersion;
		InUpdate(Identity);
		if (bStopped) return;
		const bool bQueueChanged = QueueVersion != QueueAdmissionVersion;
		const auto Restore = [this, &Identity, Next](auto& Request)
		{
			if (Request.Sequence != Next || Request.Kind != Identity.Kind || !(Request.Stamp == Identity.Stamp)) return false;
			if (Request.WorkClass != Identity.WorkClass || Request.SourcePriority != Identity.SourcePriority ||
				Request.DistanceScore != Identity.DistanceScore || Request.ForwardScore != Identity.ForwardScore ||
				Request.SourceStableKey != Identity.SourceStableKey || Request.ServiceBand != Identity.ServiceBand ||
				Request.TerrainStage != Identity.TerrainStage) ChangedQueueAdmission();
			CriticalTaskCount += int32(Identity.WorkClass == EVoxelWorkClass::Critical) - int32(Request.WorkClass == EVoxelWorkClass::Critical);
			Request.WorkClass = Identity.WorkClass;
			Request.SourcePriority = Identity.SourcePriority;
			Request.DistanceScore = Identity.DistanceScore;
			Request.ForwardScore = Identity.ForwardScore;
			Request.SourceStableKey = Identity.SourceStableKey;
			Request.ServiceBand = Identity.ServiceBand;
			Request.TerrainStage = Identity.TerrainStage;
			return true;
		};
		const auto RestoreRunning = [&Restore](FRunning& Request)
		{
			if (!Restore(Request)) return false;
			Request.Slot->Request.WorkClass = Request.WorkClass;
			Request.Slot->Request.SourcePriority = Request.SourcePriority;
			Request.Slot->Request.DistanceScore = Request.DistanceScore;
			Request.Slot->Request.ForwardScore = Request.ForwardScore;
			Request.Slot->Request.SourceStableKey = Request.SourceStableKey;
			Request.Slot->Request.ServiceBand = Request.ServiceBand;
			Request.Slot->Request.TerrainStage = Request.TerrainStage;
			return true;
		};
		if (!bQueueChanged)
		{
			if (SelectedQueue == 0)
			{
				verify(Restore(Pending[SelectedIndex]));
			}
			else if (SelectedQueue == 1)
			{
				verify(RestoreRunning(Running[SelectedIndex]));
			}
			else
			{
				verify(RestoreRunning(AwaitingApply[SelectedIndex]));
			}
		}
		else
		{
			for (FVoxelTaskRequest& Request : Pending) if (Restore(Request)) break;
			for (auto* Queue : {&Running, &AwaitingApply})
			{
				for (FRunning& Request : *Queue) if (RestoreRunning(Request)) break;
			}
			SortQueues();
		}
	}
}

void FVoxelTaskScheduler::UpdatePriorities(TFunctionRef<void(EVoxelTaskKind,
	const FVoxelTaskStamp&, EVoxelWorkClass&, int32&, double&, double&)> InUpdate)
{
	check(IsInGameThread());
	VisitPriorityStates([&InUpdate](FVoxelTaskRequest& Identity)
	{
		InUpdate(Identity.Kind, Identity.Stamp, Identity.WorkClass, Identity.SourcePriority, Identity.DistanceScore, Identity.ForwardScore);
	});
}

void FVoxelTaskScheduler::UpdateServicePriorities(TFunctionRef<void(EVoxelTaskKind,
	const FVoxelTaskStamp&, EVoxelWorkClass&, FVoxelTerrainServicePriority&)> InUpdate)
{
	check(IsInGameThread());
	VisitPriorityStates([&InUpdate](FVoxelTaskRequest& Identity)
	{
		FVoxelTerrainServicePriority Priority = ResolveServicePriority(Identity);
		EVoxelWorkClass WorkClass = Identity.WorkClass;
		InUpdate(Identity.Kind, Identity.Stamp, WorkClass, Priority);
		if (!ensureMsgf(FMath::IsFinite(Priority.DistanceCells) && Priority.DistanceCells >= 0.0 &&
			FMath::IsFinite(Priority.ForwardScore) && Priority.Band > EVoxelTerrainServiceBand::None &&
			Priority.Band < EVoxelTerrainServiceBand::Count, TEXT("Invalid terrain priority update"))) return;
		Identity.WorkClass = WorkClass;
		Identity.SourcePriority = Priority.SourcePriority;
		Identity.DistanceScore = Priority.DistanceCells;
		Identity.ForwardScore = Priority.ForwardScore;
		Identity.SourceStableKey = Priority.SourceStableKey;
		Identity.ServiceBand = Priority.Band;
	});
}

void FVoxelTaskScheduler::UpdateTerrainStages(TFunctionRef<void(EVoxelTaskKind, const FVoxelTaskStamp&, int32&)> InUpdate)
{
	check(IsInGameThread());
	VisitPriorityStates([&InUpdate](FVoxelTaskRequest& Identity)
	{
		InUpdate(Identity.Kind, Identity.Stamp, Identity.TerrainStage);
	});
}

void FVoxelTaskScheduler::SetPaused(bool bInPaused)
{
	check(IsInGameThread());
	if (bPaused != bInPaused) ChangedQueueAdmission();
	bPaused = bInPaused;
}

void FVoxelTaskScheduler::Tick(
	TFunctionRef<void(FVoxelTaskResult&&)> InApply,
	const double InMaxApplyMilliseconds,
	const bool bInInitialGeneration)
{
	check(IsInGameThread());

	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_TaskSchedulerTick);
	if (bTicking || bPaused) return;
	TGuardValue<bool> TickGuard(bTicking, true);
	bInitialGeneration = bInInitialGeneration;
	if (!bInitialGeneration) bInitialPlanSpareCapacity.Store(false);
	Diagnostics.LastAdmissionMilliseconds = 0.0;
	Diagnostics.LastResultApplyMilliseconds = 0.0;
	const auto LogFailure = [this](const FVoxelTaskResult& InResult)
	{
		if (InResult.bSuccess || InResult.bCanceled) return;
		const uint64 Failed = Diagnostics.ByKind.FindOrAdd(InResult.Kind).Failed + 1;
		// 在结果移交前记录真实原因；原失败计数仍在Apply完成后累加。
		if ((Failed & (Failed - 1)) == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel completed failure diagnostic: kind=%d failed=%llu token=%llu error=%s"),
				int32(InResult.Kind), Failed, InResult.Stamp.Token, *InResult.Error);
		}
	};

	if (bStopped)
	{
		return;
	}

	RetireCompletedTasks();

	int32 Applied = 0;
	int32 HeavyApplied = 0;
	int32 FineApplied = 0;
	int32 SurfaceApplied = 0;
	int32 MacroApplied = 0;

	auto CanApplyTerrainKind =
		[this, &FineApplied, &SurfaceApplied, &MacroApplied](const EVoxelTaskKind Kind, const bool bHeavy) -> bool
		{
			switch (Kind)
			{
			case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh:
				return !bHeavy || FineApplied < Budget.MaxFineApplyPerFrame;
			case EVoxelTaskKind::BuildSurface:
				return SurfaceApplied < Budget.MaxSurfaceApplyPerFrame;
			case EVoxelTaskKind::BuildMacro:
				return MacroApplied < Budget.MaxMacroApplyPerFrame;
			default:
				return true;
			}
		};

	const double EndTime = FrameContext ? FrameContext->Deadline(InMaxApplyMilliseconds) :
		FPlatformTime::Seconds() + FMath::Max(0.0, InMaxApplyMilliseconds) / 1000.0;
	const int32 InitialWorkerCount = bInInitialGeneration && FrameContext ?
		FMath::Min(Budget.MaxConcurrentTasks, FrameContext->GetAllocation().MaximumWorkers) : 0;
	if (FrameContext && (Running.IsEmpty() || Running.Num() < InitialWorkerCount) && !Pending.IsEmpty() && !AwaitingApply.IsEmpty())
	{
		// 初始生成即使仍有长任务，也要利用其余空位，让后台计算与主线程提交重叠。
		const double DispatchStart = FPlatformTime::Seconds();
		const double EarlyDeadline = DispatchStart + FMath::Max(0.0, EndTime - DispatchStart) * 0.25;
		if (EarlyDeadline > DispatchStart)
		{
			Pump(EarlyDeadline);
			Diagnostics.LastAdmissionMilliseconds += (FPlatformTime::Seconds() - DispatchStart) * 1000.0;
		}
	}
	const double DispatchReserveStart = FrameContext
		? FMath::Min(EndTime, FPlatformTime::Seconds() + FrameContext->RemainingMilliseconds() * 0.00075)
		: EndTime;
	const auto CanApplyBeforeDispatch = [&]()
	{
		const double Now = FPlatformTime::Seconds();
		if (Now > EndTime) return false;
		if (Applied == 0 || Now < DispatchReserveStart || (!Running.IsEmpty() && Running.Num() >= InitialWorkerCount)) return true;
		// 至少先提交一个结果。线程池空闲且队列有可派发任务时，留出共享帧时间给 Pump。
		return !Pending.ContainsByPredicate([this](const FVoxelTaskRequest& Request)
		{
			return Request.Blocked == EVoxelTaskBlockReason::None ||
				(Budget.bBorrowIdleKindSlots && Request.Blocked == EVoxelTaskBlockReason::LaneSlots);
		});
	};
	{
		const int32 ApplyLimit = Budget.MaxCompletedResultsPerFrame;
		const int32 HeavyLimit = Budget.MaxHeavyCompletedResultsPerFrame;
		const double MidApplyTime = FMath::Lerp(FPlatformTime::Seconds(), EndTime, 0.5);
		bool bCanRefill = InitialWorkerCount > 0;
		Applied = 0;
		HeavyApplied = 0;
		while (!AwaitingApply.IsEmpty() && CanApplyBeforeDispatch())
		{
			// 已提交一批结果后，短任务可能已结束但仍登记在 Running 中。在原提交时间窗内仅补派一轮。
			if (bCanRefill && Applied > 0 && !Pending.IsEmpty() &&
				(Applied >= InitialWorkerCount || FPlatformTime::Seconds() >= MidApplyTime) &&
				(Running.Num() < InitialWorkerCount || Running.ContainsByPredicate([](const FRunning& Task) { return Task.Task.CanRetire(); })))
			{
				bCanRefill = false;
				const double RefillStarted = FPlatformTime::Seconds();
				if (RefillStarted >= EndTime) break;
				Diagnostics.InitialMidApplyDispatches += Pump(FMath::Lerp(RefillStarted, EndTime, 0.25));
				const double RefillEnded = FPlatformTime::Seconds();
				Diagnostics.LastAdmissionMilliseconds += (RefillEnded - RefillStarted) * 1000.0;
				if (RefillEnded >= EndTime || bStopped) break;
			}
			// 初始生成时池中有空位，可在同一期限内多接收一批输入结果，放行依赖它们的任务。
			const bool bProducerOnly = Applied >= ApplyLimit;
			if (bProducerOnly && (Running.Num() >= InitialWorkerCount || Applied - ApplyLimit >= InitialWorkerCount))
			{
				break;
			}
			CompletedCandidates.Reset();
			for (int32 CandidateIndex = 0; CandidateIndex < AwaitingApply.Num(); ++CandidateIndex)
			{
				const FRunning& Task = AwaitingApply[CandidateIndex];
				// 环境输入捕获和原生规划结果都能唤醒下一批地形计算。保留已有的额外提交限额。
				const bool bEnvironmentCapture = Task.Kind == EVoxelTaskKind::ProjectBackground &&
					Task.bTerrainDataOnly && Task.Stamp.bHasGeometryIdentity;
				if (bProducerOnly && !bEnvironmentCapture && Task.Kind != EVoxelTaskKind::GenerateExactBase &&
					Task.Kind != EVoxelTaskKind::BuildGenerationPlan && !IsRepresentationDataKind(Task.Kind))
				{
					continue;
				}
				const FVoxelTaskResult& CandidateResult = Task.Slot->Result;
				const bool bHeavy = CandidateResult.HasHeavyApply();
				if (!CanApplyTerrainKind(Task.Kind, bHeavy) || (HeavyApplied >= HeavyLimit && bHeavy))
				{
					continue;
				}
				FVoxelTerrainServiceCandidate& Candidate = CompletedCandidates.AddDefaulted_GetRef();
				Candidate.Index = CandidateIndex;
				Candidate.Priority = ResolveServicePriority(Task.Slot->Request);
				Candidate.FirstQueuedSeconds = Task.QueuedAt;
				Candidate.Sequence = Task.Sequence;
				const double* Estimate = ApplyCostEstimates.Find(Task.Kind);
				Candidate.EstimatedMicroseconds = Estimate ? *Estimate : 50.0;
				Candidate.bRunnable = true;
				Candidate.bPublicationContinuation = Task.bPublicationContinuation;
			}
			FVoxelTerrainServiceCapacity Capacity;
			Capacity.bAllowOverdueOpportunity = FrameContext && FrameContext->IsOverdueOpportunityAvailable();
			FVoxelTerrainServiceCharge ApplyCharge;
			const int32 Index = CompletedSelection.Select(CompletedCandidates, Capacity, FPlatformTime::Seconds(), ApplyCharge);
			if (Index == INDEX_NONE) break;
			if (ApplyCharge.bOverdueOpportunity) FrameContext->ConsumeOverdueOpportunity();
			const double ServiceStart = FPlatformTime::Seconds();
			if (AwaitingApply[Index].Slot->Cancel.Load())
			{
				AwaitingApply[Index].Slot->Result.bCanceled = true;
				AwaitingApply[Index].Slot->Result.bSuccess = false;
			}
			const bool bHeavy = AwaitingApply[Index].Slot->Result.HasHeavyApply();

			FRunning Completed =
				MoveTemp(AwaitingApply[Index]);

			AwaitingApply.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			int32& OutstandingCompletions = OutstandingCompletionsByBand[int32(Completed.ExecutionBand)];
			check(OutstandingCompletions > 0);
			--OutstandingCompletions;
			Diagnostics.MaximumResultApplyWaitMilliseconds = FMath::Max(
				Diagnostics.MaximumResultApplyWaitMilliseconds, (ServiceStart - Completed.RetiredAt) * 1000.0);
			ChangedQueueAdmission();
			check(!Completed.Task.IsValid() && Completed.bServiceSettled);

			ReservedBytes -=
				Completed.ReservedBytes;

			FVoxelTaskRequest& OriginalRequest = Completed.Slot->Request;
			RemoveActive(
				Completed.Stamp,
				Completed.Kind,
				Completed.WorkClass);

			if (bHeavy)
			{
				++HeavyApplied;
			}

			switch (Completed.Kind)
			{
			case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh:
				FineApplied += bHeavy ? 1 : 0;
				break;
			case EVoxelTaskKind::BuildSurface:
				++SurfaceApplied;
				break;
			case EVoxelTaskKind::BuildMacro:
				++MacroApplied;
				break;
			default:
				break;
			}

			FVoxelTaskResult& Result =
				Completed.Slot->Result;
			Result.WorkReceipt = Completed.Slot->WorkReceipt;
			if (Result.WorkReceipt)
			{
				verify(Result.WorkReceipt->Complete(Result.ExecuteMilliseconds));
				if (Result.CustomPayload) Result.CustomPayload->WorkReceipt = Result.WorkReceipt;
				if (Result.Collision) Result.Collision->WorkReceipt = Result.WorkReceipt;
				FVoxelSectionMeshResult* Meshes[] = {Result.FineMesh.Get(),
					Result.SurfaceMesh.Get(), Result.WaterMesh.Get(), Result.MacroMesh.Get()};
				for (auto* Mesh : Meshes) if (Mesh) Mesh->WorkReceipt = Result.WorkReceipt;
			}

#if !UE_BUILD_SHIPPING
			if (!Result.bSuccess && !Result.bCanceled)
			{
				UE_LOG(LogTemp, Display, TEXT("Voxel task failure: kind=%d epoch=%llu owner=%08x%08x%08x%08x incarnation=%llu token=%llu section=(%d,%d,%d) input=%llu reserved=%llu executeMs=%.3f rejectedActual=%llu rejectedAccounted=%llu error=%s"),
					static_cast<int32>(Result.Kind), Result.Stamp.WorldEpoch,
					Result.Stamp.OwnerId.A, Result.Stamp.OwnerId.B, Result.Stamp.OwnerId.C, Result.Stamp.OwnerId.D,
					Result.Stamp.OwnerIncarnation, Result.Stamp.Token,
					Result.Stamp.Section.X, Result.Stamp.Section.Y, Result.Stamp.Section.Z,
					OriginalRequest.InputBytes, OriginalRequest.ReservedBytes, Result.ExecuteMilliseconds,
					Result.RejectedResultBytes, Result.RejectedAccountedBytes, *Result.Error);
			}
#endif

			LogFailure(Result);
			/**
			 * Move 前缓存 diagnostics。
			 */
			const bool bResultSuccess =
				Result.bSuccess;

			const bool bResultCanceled =
				Result.bCanceled;

			const double QueueMilliseconds =
				Result.QueueMilliseconds;

			const double ExecuteMilliseconds =
				Result.ExecuteMilliseconds;

			const double ApplyStart =
				FPlatformTime::Seconds();

			if (OriginalRequest.Apply)
			{
				OriginalRequest.Apply(
					MoveTemp(Result));
			}
			else
			{
				InApply(
					MoveTemp(Result));
			}

			const double ApplyEnd =
				FPlatformTime::Seconds();

			FVoxelTaskResult Sample;

			Sample.Kind =
				Completed.Kind;

			Sample.Stamp =
				Completed.Stamp;

			Sample.bSuccess =
				bResultSuccess;

			Sample.bCanceled =
				bResultCanceled;

			Sample.QueueMilliseconds =
				QueueMilliseconds;

			Sample.ExecuteMilliseconds =
				ExecuteMilliseconds;

			Sample.ApplyMilliseconds =
				(ApplyEnd -
				 ApplyStart) *
				1000.0;
			Diagnostics.LastResultApplyMilliseconds += Sample.ApplyMilliseconds;
			const double ActualApply = FMath::Max(1.0, (ApplyEnd - ServiceStart) * 1000000.0);
			CompletedSelection.Settle(ApplyCharge.Serial, ActualApply);
			double& ApplyEstimate = ApplyCostEstimates.FindOrAdd(Completed.Kind, ActualApply);
			ApplyEstimate = FMath::Lerp(ApplyEstimate, ActualApply, 0.15);

			RecordCompletedResult(
				Sample);

			if (bProducerOnly) ++Diagnostics.InitialProducerResultsAppliedAboveLimit;
			++Applied;
		}

		while (!bStopped && !Canceled.IsEmpty() && Applied < ApplyLimit && CanApplyBeforeDispatch())
		{
			FCompleted Completed = Canceled.Pop(EAllowShrinking::No);

			FVoxelTaskResult Sample;
			Sample.Kind = Completed.Result.Kind;
			Sample.Stamp = Completed.Result.Stamp;
			Sample.bCanceled = Completed.Result.bCanceled;
			Sample.bSuccess = Completed.Result.bSuccess;
			Sample.ExecuteMilliseconds = Completed.Result.ExecuteMilliseconds;
			LogFailure(Completed.Result);

#if !UE_BUILD_SHIPPING
			if (!Completed.Result.bCanceled)
			{
				UE_LOG(LogTemp, Display, TEXT("Voxel task admission failure: kind=%d epoch=%llu token=%llu blocked=%u input=%llu reserved=%llu error=%s"),
					int32(Completed.Result.Kind), Completed.Result.Stamp.WorldEpoch, Completed.Result.Stamp.Token,
					uint16(Completed.Request.Blocked), Completed.Request.InputBytes, Completed.Request.ReservedBytes, *Completed.Result.Error);
			}
#endif

			const double ApplyStart =
				FPlatformTime::Seconds();

			if (Completed.Request.Apply)
			{
				Completed.Request.Apply(
					MoveTemp(Completed.Result));
			}
			else
			{
				InApply(
					MoveTemp(Completed.Result));
			}

			Sample.ApplyMilliseconds =
				(FPlatformTime::Seconds() - ApplyStart) *
				1000.0;
			Diagnostics.LastResultApplyMilliseconds += Sample.ApplyMilliseconds;

			RecordCompletedResult(Sample);
			++Applied;
		}
	}

	const double AdmissionStart = FPlatformTime::Seconds();
	Pump();
	Diagnostics.LastAdmissionMilliseconds += (FPlatformTime::Seconds() - AdmissionStart) * 1000.0;
	FlushSectionIdleNotifications();
	LogAdmissionStall(FPlatformTime::Seconds());
}

void FVoxelTaskScheduler::LogAdmissionStall(const double InNow)
{
#if !UE_BUILD_SHIPPING
	if (!Running.IsEmpty() || (Pending.IsEmpty() && AdmissionAttempts.IsEmpty()))
	{
		AdmissionStallStarted = -1.0;
		return;
	}
	if (AdmissionStallStarted < 0.0) AdmissionStallStarted = InNow;
	if (InNow - AdmissionStallStarted < 5.0 || InNow - LastAdmissionStallLog < 15.0) return;
	if (Pending.IsEmpty())
	{
		bool bHasBlocked = false;
		for (const auto& Pair : AdmissionAttempts) bHasBlocked |= Pair.Value.Blocked != EVoxelTaskBlockReason::None;
		if (!bHasBlocked)
		{
			AdmissionStallStarted = -1.0;
			return;
		}
	}
	LastAdmissionStallLog = InNow;
	UE_LOG(LogTemp, Warning, TEXT("Voxel scheduler admission stalled: epoch=%llu noRunningSeconds=%.3f pending=%d admissionAttempts=%d resultReserved=%llu queuedInput=%llu backingAdmission=%d"),
		ControlConsumer.WorldEpoch, InNow - AdmissionStallStarted, Pending.Num(), AdmissionAttempts.Num(), ReservedBytes, QueuedInputBytes, int32(BackingAdmission));
	int32 Printed = 0;
	for (const auto& Request : Pending)
	{
		if (Printed++ == 8) break;
		UE_LOG(LogTemp, Warning, TEXT("Voxel stalled task: kind=%d epoch=%llu owner=%08x%08x%08x%08x token=%llu section=(%d,%d,%d) blocked=%u queuedSeconds=%.3f runnableWaitSeconds=%.3f input=%llu unleasedResult=%llu bindingInput=%llu requiredInput=%llu requiredLeases=%d receiptWait=%d receiptVersion=%llu"),
			int32(Request.Kind), Request.Stamp.WorldEpoch, Request.Stamp.OwnerId.A, Request.Stamp.OwnerId.B, Request.Stamp.OwnerId.C, Request.Stamp.OwnerId.D,
			Request.Stamp.Token, Request.Stamp.Section.X, Request.Stamp.Section.Y, Request.Stamp.Section.Z, uint32(Request.Blocked),
			FMath::Max(0.0, InNow - Request.QueuedAt),
			Request.FirstRunnableSeconds >= 0.0 ? FMath::Max(0.0, InNow - Request.FirstRunnableSeconds) : -1.0,
			Request.InputBytes, Request.ReservedBytes,
			Request.GetBindingBytes(), Request.GetRequiredBindingInputBytes(), Request.GetRequiredBindingInputLeaseCount(),
			Request.bReceiptCapacityBlocked, Request.ReceiptCapacityVersion);
	}
	Printed = 0;
	for (const auto& Pair : AdmissionAttempts)
	{
		if (Pair.Value.Blocked == EVoxelTaskBlockReason::None) continue;
		if (Printed++ == 8) break;
		UE_LOG(LogTemp, Warning, TEXT("Voxel stalled admission: kind=%d epoch=%llu owner=%08x%08x%08x%08x token=%llu section=(%d,%d,%d) blocked=%u ageSeconds=%.3f input=%llu unleasedResult=%llu rejections=%llu"),
			int32(Pair.Key.Kind), Pair.Key.Stamp.WorldEpoch, Pair.Key.Stamp.OwnerId.A, Pair.Key.Stamp.OwnerId.B, Pair.Key.Stamp.OwnerId.C, Pair.Key.Stamp.OwnerId.D,
			Pair.Key.Stamp.Token, Pair.Key.Stamp.Section.X, Pair.Key.Stamp.Section.Y, Pair.Key.Stamp.Section.Z, uint32(Pair.Value.Blocked),
			FMath::Max(0.0, InNow - Pair.Value.FirstRequested), Pair.Value.InputBytes, Pair.Value.ResultBytes, Pair.Value.Rejections);
	}
	// 固定数量的最大租约足以定位持有者；诊断不分配新的全账本副本。
	const FVoxelTerrainResources* Ledgers[] = {&TerrainResources.Get(), &RuntimeResources.Get()};
	const TCHAR* LedgerNames[] = {TEXT("terrain"), TEXT("runtime")};
	for (int32 LedgerIndex = 0; LedgerIndex < UE_ARRAY_COUNT(Ledgers); ++LedgerIndex)
	{
		for (int32 PoolIndex = 0; PoolIndex < int32(EVoxelTerrainResourcePool::Count); ++PoolIndex)
		{
			FVoxelTerrainResourceGrantSnapshot Largest[4];
			const auto Grants = Ledgers[LedgerIndex]->SnapshotGrants(EVoxelTerrainResourcePool(PoolIndex), MakeArrayView(Largest));
			const auto& State = Grants.Resources;
			const uint64 Limits[] = {State.Limits.InputBytes, State.Limits.WorkingBytes, State.Limits.StagedBytes, State.Limits.ResidentBytes, State.Limits.OverlapBytes};
			UE_LOG(LogTemp, Warning, TEXT("Voxel stalled resource pool: ledger=%s pool=%d used=%llu limit=%llu free=%llu version=%llu releaseVersion=%llu publishedRetirement=%llu leaseCount=%d ledgerBytes=%llu handleBytes=%llu rootInput=%llu"),
				LedgerNames[LedgerIndex], PoolIndex, State.Used[PoolIndex], Limits[PoolIndex],
				Limits[PoolIndex] > State.Used[PoolIndex] ? Limits[PoolIndex] - State.Used[PoolIndex] : 0,
				State.Version, State.ReleaseVersion, State.PublishedRetirementVersion, State.LeaseCount, State.LedgerMetadataBytes, State.LeaseHandleBytes, State.RootInputBytes);
			for (int32 Index = 0; Index < Grants.LargestCount; ++Index)
			{
				const auto& Grant = Largest[Index];
				const auto& Consumer = Grant.Consumer;
				UE_LOG(LogTemp, Warning, TEXT("Voxel stalled lease: ledger=%s pool=%d serial=%llu bytes=%llu published=%d consumerKind=%d epoch=%llu owner=%08x%08x%08x%08x incarnation=%llu request=%llu min=(%d,%d,%d) max=(%d,%d,%d)"),
					LedgerNames[LedgerIndex], PoolIndex, Grant.Serial, Grant.Bytes, Grant.bPublished, int32(Consumer.Kind), Consumer.WorldEpoch,
					Consumer.OwnerId.A, Consumer.OwnerId.B, Consumer.OwnerId.C, Consumer.OwnerId.D, Consumer.OwnerIncarnation, Consumer.RequestSerial,
					Consumer.Min.X, Consumer.Min.Y, Consumer.Min.Z, Consumer.Max.X, Consumer.Max.Y, Consumer.Max.Z);
			}
		}
	}
#endif
}

void FVoxelTaskScheduler::CancelSection(
	const FIntVector& InSection)
{
	check(IsInGameThread());
	for (auto It = AdmissionAttempts.CreateIterator(); It; ++It)
	{
		if (UsesSectionKey(It.Key().Kind) && It.Key().Stamp.Section == InSection)
		{
			UnlinkAdmission(It.Key(), It.Value());
			It.RemoveCurrent();
		}
	}

	for (int32 Index = Pending.Num() - 1;
		Index >= 0;
		--Index)
	{
		if (Pending[Index].Stamp.Section != InSection ||
			!UsesSectionKey(Pending[Index].Kind))
		{
			continue;
		}

		QueuedInputBytes -=
			Pending[Index].InputBytes;

		FVoxelTaskRequest Request =
			MoveTemp(Pending[Index]);

		Pending.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		ChangedQueueAdmission();

		RemoveActive(
			Request.Stamp,
			Request.Kind,
			Request.WorkClass);

		QueueCanceled(
			MoveTemp(Request));
	}

	for (auto* Queue : {&Running, &AwaitingApply})
	{
		for (FRunning& Task : *Queue)
		{
			if (UsesSectionKey(Task.Kind) && Task.Stamp.Section == InSection)
			{
				Task.Slot->Cancel.Store(true);
			}
		}
	}
	FlushSectionIdleNotifications();
}

void FVoxelTaskScheduler::CancelAttempt(const FVoxelTaskKey& InKey, const uint64 InSequence)
{
	if (const FAdmissionAttempt* Attempt = AdmissionAttempts.Find(InKey); Attempt && Attempt->Sequence == InSequence)
	{
		RemoveAdmission(InKey);
	}
	const int32 PendingIndex = Pending.IndexOfByPredicate([&InKey, InSequence](const FVoxelTaskRequest& Request)
	{
		return Request.Sequence == InSequence && Request.Kind == InKey.Kind && Request.Stamp == InKey.Stamp;
	});
	if (PendingIndex != INDEX_NONE)
	{
		FVoxelTaskRequest Request = MoveTemp(Pending[PendingIndex]);
		Pending.RemoveAtSwap(PendingIndex, 1, EAllowShrinking::No);
		ChangedQueueAdmission();
		QueuedInputBytes -= Request.InputBytes;
		RemoveActive(Request.Stamp, Request.Kind, Request.WorkClass);
		QueueCanceled(MoveTemp(Request));
	}
	for (auto* Queue : {&Running, &AwaitingApply})
	{
		for (FRunning& Request : *Queue)
		{
			if (Request.Sequence == InSequence && Request.Kind == InKey.Kind && Request.Stamp == InKey.Stamp)
			{
				Request.Slot->Cancel.Store(true);
			}
		}
	}
}

void FVoxelTaskScheduler::CancelTask(const EVoxelTaskKind InKind, const FVoxelTaskStamp& InStamp)
{
	check(IsInGameThread());
	const FVoxelTaskKey Key{InKind, InStamp};
	if (const FAdmissionAttempt* Attempt = AdmissionAttempts.Find(Key))
	{
		const uint64 Sequence = Attempt->Sequence;
		CancelAttempt(Key, Sequence);
	}
	FlushSectionIdleNotifications();
}

void FVoxelTaskScheduler::CancelMatching(
	TFunctionRef<bool(EVoxelTaskKind, const FVoxelTaskStamp&)> InPredicate)
{
	check(IsInGameThread());
	const uint64 LastInitialSequence = NextSequence;
	FCancellationCursor Cursor;
	Cursor.Previous = CancellationCursor;
	Cursor.Next = AdmissionHead;
	TGuardValue<FCancellationCursor*> CursorGuard(CancellationCursor, &Cursor);
	// Preserve initial sequence order without rescanning the map. Predicates may
	// remove entries or reenter cancellation; unlinking repairs every live cursor.
	while (Cursor.Next.Kind != EVoxelTaskKind::None)
	{
		const FVoxelTaskKey Key = Cursor.Next;
		const auto& Attempt = AdmissionAttempts.FindChecked(Key);
		const uint64 Sequence = Attempt.Sequence;
		if (Sequence > LastInitialSequence) break;
		Cursor.Next = Attempt.Next;
		if (!InPredicate(Key.Kind, Key.Stamp)) continue;
		CancelAttempt(Key, Sequence);
	}
	FlushSectionIdleNotifications();
}

void FVoxelTaskScheduler::StopAndJoin()
{
	if (bStopped &&
		Running.IsEmpty() && AwaitingApply.IsEmpty())
	{
		return;
	}

	bStopped = true;
	ChangedQueueAdmission();

	for (auto* Queue : {&Running, &AwaitingApply})
	{
		for (FRunning& Task : *Queue)
		{
			Task.Slot->Cancel.Store(true);
		}
	}

	for (auto* Queue : {&Running, &AwaitingApply})
	{
		for (FRunning& Task : *Queue)
		{
			Task.Task.Wait();
			while (!Task.Task.CanRetire())
			{
				FPlatformProcess::YieldThread();
			}
			Task.Task.Retire();
			if (Task.NativeLease) verify(Task.NativeLease->Resize(Task.BudgetErrorBytes));
			if (Task.Slot->WorkReceipt)
			{
				Task.Slot->WorkReceipt->Complete(Task.Slot->Result.ExecuteMilliseconds);
				Task.Slot->WorkReceipt->Resolve(false);
			}
			UE_LOG(
				LogTemp,
				Display,
				TEXT("Waiting for voxel task shutdown: kind=%d executeMs=%.2f"),
				static_cast<int32>(Task.Kind),
				Task.Slot->Result.ExecuteMilliseconds);
			if (!Task.bServiceSettled)
			{
				WorkerSelection.Settle(Task.ServiceChargeSerial, Task.Slot->ExecuteMicroseconds);
				Task.ServiceChargeSerial = 0;
				Task.bServiceSettled = true;
			}
		}
	}

	Pending.Empty();
	WorkerSelection.Reset();
	CompletedSelection.Reset();
	ClearAdmissions();
	Running.Empty();
	AwaitingApply.Empty();
	Canceled.Empty();
	if (RootInputBytes != 0) GetSchedulerAllocation(*this).TerrainWorkers.Reset();

	ActiveKeys.Empty();
	SectionTaskCounts.Empty();
	FreeBacking();

	QueuedInputBytes = 0;
	RunningContinuationInputBytes = 0;
	ReservedBytes = 0;
	CriticalTaskCount = 0;
}

bool FVoxelTaskScheduler::Has(
	const FVoxelTaskStamp& InStamp,
	const EVoxelTaskKind InKind) const
{
	return ActiveKeys.Contains({
		InKind,
		InStamp
	});
}

bool FVoxelTaskScheduler::HasSectionTask(
	const FIntVector& InSection) const
{
	const int32* Count =
		SectionTaskCounts.Find(
			InSection);

	return Count &&
		*Count > 0;
}

#if WITH_DEV_AUTOMATION_TESTS
void FVoxelTaskScheduler::SetSectionIdleCallback(TFunction<void(const FIntVector&)> InCallback)
{
	check(IsInGameThread());
	check(bAllowPassive && !ControlConsumer.IsValid());
	SectionIdleCallback = MoveTemp(InCallback);
	++IdleBindingGeneration;
}
#endif

void FVoxelTaskScheduler::ClearSectionIdleCallback()
{
	check(IsInGameThread());
	SectionIdleCallback = nullptr;
	IdleBindingLease.Reset();
	++IdleBindingGeneration;
}

int32 FVoxelTaskScheduler::ActiveCount() const
{
	return Running.Num() + AwaitingApply.Num();
}

int32 FVoxelTaskScheduler::CriticalCount() const
{
	return CriticalTaskCount;
}

void FVoxelTaskScheduler::BindFrameContext(const FVoxelTerrainFrameContext& InFrameContext)
{
	check(IsInGameThread());
	FrameContext = &InFrameContext;
}

void FVoxelTaskScheduler::SetBudget(
	const FVoxelTaskBudget& InBudget)
{
	check(IsInGameThread());
	if (!bStopped && RootInputBytes != 0)
	{
		auto& Allocation = GetSchedulerAllocation(*this);
		if (!Allocation.bTerrainBackendConfigured)
		{
			Allocation.bTerrainBackendConfigured = true;
			if (CVarVoxelDedicatedWorkerPool.GetValueOnGameThread() != 0 && FPlatformProcess::SupportsMultithreading())
			{
				Allocation.TerrainWorkers = AcquireTerrainWorkerPool();
			}
		}
	}
	const int32 PreviousPending = Budget.MaxPendingTasks;
	const int32 PreviousWorkers = Budget.MaxConcurrentTasks;
	const int32 PreviousCoarse = Budget.MaxPendingCoarseTerrainTasks;
	const uint64 PreviousInput = Budget.MaxInputBytes;

	Budget.MaxConcurrentTasks =
		FMath::Max(
			1,
			InBudget.MaxConcurrentTasks);
	Budget.CriticalReservedTasks = FMath::Clamp(
		InBudget.CriticalReservedTasks,
		1,
		FMath::Max(1, Budget.MaxConcurrentTasks - 1));

	Budget.MaxPendingTasks =
		FMath::Max(
			1,
			InBudget.MaxPendingTasks);

	Budget.MaxReservedBytes =
		FMath::Max<uint64>(
			1,
			InBudget.MaxReservedBytes);

	Budget.MaxInputBytes =
		FMath::Max<uint64>(
			1,
			InBudget.MaxInputBytes);

	Budget.MaxCompletedResultsPerFrame =
		FMath::Max(
			1,
			InBudget.MaxCompletedResultsPerFrame);

	Budget.MaxHeavyCompletedResultsPerFrame =
		FMath::Clamp(
			InBudget.MaxHeavyCompletedResultsPerFrame,
			1,
			Budget.MaxCompletedResultsPerFrame);

	Budget.MaxFineApplyPerFrame =
		FMath::Clamp(
			InBudget.MaxFineApplyPerFrame,
			1,
			Budget.MaxCompletedResultsPerFrame);
	Budget.MaxSurfaceApplyPerFrame =
		FMath::Clamp(
			InBudget.MaxSurfaceApplyPerFrame,
			1,
			Budget.MaxCompletedResultsPerFrame);
	Budget.MaxMacroApplyPerFrame =
		FMath::Clamp(
			InBudget.MaxMacroApplyPerFrame,
			1,
			Budget.MaxCompletedResultsPerFrame);

	Budget.MaxConcurrentSurfaceTasks =
		FMath::Max(1, InBudget.MaxConcurrentSurfaceTasks);
	Budget.MaxConcurrentMacroTasks =
		FMath::Max(1, InBudget.MaxConcurrentMacroTasks);

	Budget.MaxConcurrentCoarseTerrainTasks =
		FMath::Clamp(
			InBudget.MaxConcurrentCoarseTerrainTasks,
			1,
			Budget.MaxConcurrentTasks);

	Budget.MaxPendingCoarseTerrainTasks =
		FMath::Clamp(
			InBudget.MaxPendingCoarseTerrainTasks,
			1,
			Budget.MaxPendingTasks);
	Budget.MaxWaitingDependencyTasks = FMath::Max(0, InBudget.MaxWaitingDependencyTasks);
	Budget.bBorrowIdleKindSlots = InBudget.bBorrowIdleKindSlots;
	if (PreviousWorkers != Budget.MaxConcurrentTasks) bInitialPlanSpareCapacity.Store(false);
	if (PreviousPending != Budget.MaxPendingTasks || PreviousCoarse != Budget.MaxPendingCoarseTerrainTasks ||
		PreviousInput != Budget.MaxInputBytes) ChangedQueueAdmission();
}

void FVoxelTaskScheduler::SetObservedTerrainStage(const int32 InStage)
{
	check(IsInGameThread());
	ObservedTerrainStage = FMath::Clamp(InStage, 0, 3);
}



FVoxelTaskDiagnostics
FVoxelTaskScheduler::GetDiagnostics() const
{
	check(IsInGameThread());

	FVoxelTaskDiagnostics Result =
		Diagnostics;

	Result.Pending =
		Pending.Num();

	Result.Running = 0;
	Result.NativeInFlight = 0;
	Result.CompletedAwaitingApply = AwaitingApply.Num();
	Result.bWorkerSelectionFault = WorkerSelection.HasAccountingFault();
	Result.bCompletedSelectionFault = CompletedSelection.HasAccountingFault();
	Result.CompletedSelectionAdmission = CompletedSelection.GetLastResourceAdmission();
	Result.CriticalAdmissionDeferrals = CriticalAdmissionDeferrals;
	Result.CriticalPending = 0;
	Result.PendingWithoutWorkReceipt = 0;
	Result.ReceiptCapacityBlockedRequests = 0;
	Result.ReceiptRegistrationBlockedRequests = 0;
	for (const FVoxelTaskRequest& Request : Pending)
	{
		Result.CriticalPending += Request.WorkClass == EVoxelWorkClass::Critical ? 1 : 0;
		if (Request.Blocked == EVoxelTaskBlockReason::None && !HasCompletionCapacity(ResolveServicePriority(Request).Band))
			++Result.RunnablePendingAtCompletionCapacity;
		Result.PendingWithoutWorkReceipt += !Request.WorkReceipt ? 1 : 0;
		Result.ReceiptCapacityBlockedRequests += Request.bReceiptCapacityBlocked ? 1 : 0;
		Result.ReceiptRegistrationBlockedRequests += Request.bReceiptRegistrationBlocked ? 1 : 0;
	}
	Result.CriticalRunning = 0;
	for (const FRunning& Task : Running)
	{
		Result.CriticalRunning += !Task.Task.CanRetire() && Task.WorkClass == EVoxelWorkClass::Critical ? 1 : 0;
	}

	Result.Critical =
		CriticalTaskCount;

	Result.ReservedBytes =
		ReservedBytes;

	Result.QueuedInputBytes =
		QueuedInputBytes;

	Result.PendingByKind.Reset();
	for (const FVoxelTaskRequest& Request : Pending)
	{
		++Result.PendingByKind.FindOrAdd(Request.Kind);
	}
	Result.AdmissionBlockedByKind.Reset();
	Result.AdmissionBlockedRequests = 0;
	for (const auto& Pair : AdmissionAttempts)
	{
		if (Pair.Value.Blocked == EVoxelTaskBlockReason::None) continue;
		++Result.AdmissionBlockedRequests;
		for (uint16 Flag = 1; Flag <= static_cast<uint16>(EVoxelTaskBlockReason::CompletionBackpressure); Flag <<= 1)
		{
			if (static_cast<uint16>(Pair.Value.Blocked) & Flag)
				++Result.AdmissionBlockedByKind.FindOrAdd(Pair.Key.Kind).FindOrAdd(static_cast<EVoxelTaskBlockReason>(Flag));
		}
		Result.OldestAdmissionWaitSeconds = FMath::Max(Result.OldestAdmissionWaitSeconds,
			FPlatformTime::Seconds() - Pair.Value.FirstRequested);
	}
	Result.BlockedByKind.Reset();
	Result.BlockedRequests = 0;
	for (const FVoxelTaskRequest& Request : Pending)
	{
		if (Request.Blocked == EVoxelTaskBlockReason::None) continue;
		++Result.BlockedRequests;
		for (uint16 Flag = 1; Flag <= static_cast<uint16>(EVoxelTaskBlockReason::CompletionBackpressure); Flag <<= 1)
		{
			if (static_cast<uint16>(Request.Blocked) & Flag)
				++Result.BlockedByKind.FindOrAdd(Request.Kind).FindOrAdd(static_cast<EVoxelTaskBlockReason>(Flag));
		}
	}
	Result.RunningByKind.Reset();
	Result.CompletedAwaitingApplyByKind.Reset();
	for (const FRunning& Task : AwaitingApply)
	{
		++Result.CompletedAwaitingApplyByKind.FindOrAdd(Task.Kind);
	}
	for (const FRunning& Task : Running)
	{
		if (Task.Task.CanRetire())
		{
			++Result.CompletedAwaitingRetirement;
			++Result.CompletedAwaitingApply;
			++Result.CompletedAwaitingApplyByKind.FindOrAdd(Task.Kind);
		}
		else
		{
			++Result.NativeInFlight;
			++Result.Running;
			++Result.RunningByKind.FindOrAdd(Task.Kind);
		}
	}

	return Result;
}

FVoxelTerrainServicePriority FVoxelTaskScheduler::ResolveServicePriority(const FVoxelTaskRequest& InRequest)
{
	FVoxelTerrainServicePriority Result;
	Result.DistanceCells = InRequest.DistanceScore;
	Result.ForwardScore = InRequest.ForwardScore;
	Result.SourcePriority = InRequest.SourcePriority;
	Result.SourceStableKey = InRequest.SourceStableKey;
	if (InRequest.ServiceBand != EVoxelTerrainServiceBand::None)
	{
		Result.Band = InRequest.ServiceBand;
		return Result;
	}
	const bool bNearRole = InRequest.WorkClass == EVoxelWorkClass::Critical ||
		InRequest.WorkClass == EVoxelWorkClass::Warmup || InRequest.WorkClass == EVoxelWorkClass::Interactive ||
		InRequest.Kind == EVoxelTaskKind::BuildCollision || InRequest.Kind == EVoxelTaskKind::BuildNavigation;
	if (bNearRole || ((InRequest.Kind == EVoxelTaskKind::GenerateExactBase || InRequest.Kind == EVoxelTaskKind::BuildFineMesh ||
		InRequest.Kind == EVoxelTaskKind::DecodeOverlay) && InRequest.DistanceScore <= 80.0))
	{
		Result.Band = InRequest.DistanceScore <= 32.0 ? EVoxelTerrainServiceBand::P0 : EVoxelTerrainServiceBand::P1;
		return Result;
	}
	switch (InRequest.Kind)
	{
	case EVoxelTaskKind::GenerateExactBase:
	case EVoxelTaskKind::BuildFineShard:
		case EVoxelTaskKind::BuildFineMesh:
	case EVoxelTaskKind::DecodeOverlay:
		Result.Band = EVoxelTerrainServiceBand::P2;
		break;
	case EVoxelTaskKind::GenerateSurface:
	case EVoxelTaskKind::BuildSurface:
	case EVoxelTaskKind::BuildWater:
		Result.Band = EVoxelTerrainServiceBand::P4;
		break;
	case EVoxelTaskKind::GenerateMacro:
	case EVoxelTaskKind::BuildMacro:
		Result.Band = EVoxelTerrainServiceBand::P5;
		break;
	case EVoxelTaskKind::BuildViewCoverage:
		Result.Band = static_cast<EVoxelTerrainServiceBand>(static_cast<uint8>(EVoxelTerrainServiceBand::P2) +
			FMath::Clamp(InRequest.TerrainStage, 0, 3));
		break;
	default:
		Result.Band = EVoxelTerrainServiceBand::P6;
		break;
	}
	return Result;
}

bool FVoxelTaskScheduler::IsHigherPriority(const FVoxelTaskRequest& InA, const FVoxelTaskRequest& InB)
{
	const FVoxelTerrainServicePriority First = ResolveServicePriority(InA);
	const FVoxelTerrainServicePriority Second = ResolveServicePriority(InB);
	if (First != Second)
	{
		return FVoxelTerrainWorkSelection::HigherPriority(First, Second);
	}
	if (InA.QueuedAt != InB.QueuedAt)
	{
		return InA.QueuedAt < InB.QueuedAt;
	}
	return InA.Sequence < InB.Sequence;
}

bool FVoxelTaskResult::HasHeavyApply() const
{
	if (bCanceled || !bSuccess || bContinue) return false;
	if (Kind == EVoxelTaskKind::BuildFineShard)
	{
		const auto Geometry = StaticCastSharedPtr<const FVoxelFineShardGeometry>(CustomPayload);
		return !Geometry || !Geometry->bKnownEmpty;
	}
	if (Kind == EVoxelTaskKind::BuildFineMesh)
	{
		// 空网格只更新就绪/版本状态，不占据实体网格每帧一次的重发布配额。
		const TSharedPtr<FVoxelSectionMeshResult, ESPMode::ThreadSafe>& Mesh = FineMesh;
		return Mesh && Mesh->Batches.ContainsByPredicate([](const FVoxelRenderBatch& Batch)
		{
			return !Batch.Mesh.Triangles.IsEmpty();
		});
	}
	switch (Kind)
	{
	case EVoxelTaskKind::BuildCollision:
	case EVoxelTaskKind::BuildNavigation:
	case EVoxelTaskKind::BuildSurface:
	case EVoxelTaskKind::BuildWater:
	case EVoxelTaskKind::BuildMacro:
		return true;

	default:
		return false;
	}
}

bool FVoxelTaskScheduler::UsesSectionKey(
	const EVoxelTaskKind InKind)
{
	switch (InKind)
	{
	case EVoxelTaskKind::GenerateExactBase:
	case EVoxelTaskKind::BuildCollision:
	case EVoxelTaskKind::BuildNavigation:
	case EVoxelTaskKind::BuildFineMesh:
	case EVoxelTaskKind::DecodeOverlay:
	case EVoxelTaskKind::EncodeRegion:
		return true;

	default:
		return false;
	}
}

int32 FVoxelTaskScheduler::RunningCount(const EVoxelTaskKind InKind) const
{
	int32 Count = 0;
	for (const FRunning& Task : Running)
	{
		Count += Task.Kind == InKind ? 1 : 0;
	}
	return Count;
}

bool FVoxelTaskScheduler::CanStartKind(const EVoxelTaskKind InKind) const
{
	if (IsRepresentationDataKind(InKind))
	{
		const int32 DataRunning = RunningCount(EVoxelTaskKind::GenerateSurface) + RunningCount(EVoxelTaskKind::GenerateMacro);
		if (DataRunning >= FMath::Max(1, Budget.MaxConcurrentTasks / 2)) return false;
	}
	if (IsCoarseTerrainKind(InKind) &&
		RunningCount(EVoxelTaskKind::BuildSurface) +
			RunningCount(EVoxelTaskKind::BuildMacro) >=
			Budget.MaxConcurrentCoarseTerrainTasks)
	{
		return false;
	}

	switch (InKind)
	{
	case EVoxelTaskKind::BuildSurface:
		return RunningCount(InKind) < Budget.MaxConcurrentSurfaceTasks;
	case EVoxelTaskKind::BuildMacro:
		return RunningCount(InKind) < Budget.MaxConcurrentMacroTasks;
	default:
		return true;
	}
}

void FVoxelTaskScheduler::RetireCompletedTasks()
{
	check(IsInGameThread());
	for (int32 Index = Running.Num() - 1; Index >= 0; --Index)
	{
		if (!Running[Index].Task.CanRetire()) continue;
		FRunning Completed = MoveTemp(Running[Index]);
		Running.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		ChangedQueueAdmission();
		Completed.Task.Retire();
		check(!Completed.bServiceSettled);
		verify(WorkerSelection.Settle(Completed.ServiceChargeSerial, Completed.Slot->ExecuteMicroseconds));
		Completed.ServiceChargeSerial = 0;
		Completed.bServiceSettled = true;
		const double ActualCost = FMath::Max(1.0, Completed.Slot->ExecuteMicroseconds);
		double& Estimate = WorkerCostEstimates.FindOrAdd(Completed.Kind, ActualCost);
		Estimate = FMath::Lerp(Estimate, ActualCost, 0.15);
		auto& Request = Completed.Slot->Request;
		auto& Result = Completed.Slot->Result;
		const bool bContinue = Request.bResumable && Result.bSuccess && Result.bContinue &&
			!Result.bCanceled && !Completed.Slot->Cancel.Load();
		if (bContinue)
		{
			// 续算没有 Apply 正文，原生任务退休后直接归还后台调度；最终结果单独等待主线程接收。
			int32& OutstandingCompletions = OutstandingCompletionsByBand[int32(Completed.ExecutionBand)];
			check(OutstandingCompletions > 0);
			--OutstandingCompletions;
			ReservedBytes -= Completed.ReservedBytes;
			RunningContinuationInputBytes -= Request.InputBytes;
			QueuedInputBytes += Request.InputBytes;
			Request.AccumulatedExecuteMilliseconds = Result.ExecuteMilliseconds;
			FVoxelTaskRequest Continuation = MoveTemp(Request);
			Continuation.FirstRunnableSeconds = -1.0;
			Request = FVoxelTaskRequest();
			Result = FVoxelTaskResult();
			Continuation.ExecutionReservation = MoveTemp(Completed.ExecutionReservation);
			check(Pending.Num() < Pending.Max());
			Pending.Add(MoveTemp(Continuation));
			ChangedQueueAdmission();
			++Diagnostics.ContinuationSlicesRetired;
			continue;
		}
		if (Request.bResumable)
		{
			check(RunningContinuationInputBytes >= Request.InputBytes);
			RunningContinuationInputBytes -= Request.InputBytes;
		}
		// 执行结束到退休之间也可能取消续算，此时执行绑定还没有在后台释放。
		if (Request.Execute || Request.GetBlockReason)
		{
			Request.ReleaseExecutionBindings();
		}
		if (Completed.NativeLease)
		{
			verify(Completed.NativeLease->Resize(Completed.BudgetErrorBytes));
		}
		// 提交绑定与结果授额继续存活；计算输入的接纳额度已归还。
		check(AwaitingApply.Num() < AwaitingApply.Max());
		Completed.RetiredAt = FPlatformTime::Seconds();
		AwaitingApply.Add(MoveTemp(Completed));
		Diagnostics.PeakCompletedAwaitingApply = FMath::Max(Diagnostics.PeakCompletedAwaitingApply, AwaitingApply.Num());
	}
}

int32 FVoxelTaskScheduler::Pump(const double InDispatchDeadline)
{
	if (bPaused) return 0;
	if (EnqueueBatchDepth > 0)
	{
		bBatchPumpRequested = true;
		return 0;
	}
	if (bPumping) return 0;
	TGuardValue<bool> PumpGuard(bPumping, true);
	RetireCompletedTasks();
	const int32 MaximumWorkers = FrameContext ? FMath::Min(Budget.MaxConcurrentTasks, FrameContext->GetAllocation().MaximumWorkers) : Budget.MaxConcurrentTasks;
	const double Deadline = FrameContext ? FMath::Min(InDispatchDeadline, FrameContext->Deadline()) : InDispatchDeadline;
	TArray<uint64, TFixedAllocator<64>> ReceiptBlocked;
	bool bUnframedOverdueOpportunityAvailable = true;
	if (!PrepareQueues(0)) return 0;
	if (!bStopped && Running.Num() < MaximumWorkers && !Pending.IsEmpty() && FPlatformTime::Seconds() < Deadline)
	{
		RefreshBlockReasons();
	}
	using FReceiptController = SharedPointerInternals::TReferenceControllerWithDeleter<FVoxelTerrainWorkReceipt,
		FReceiptDeleter, ESPMode::ThreadSafe>;
	const uint64 ReceiptBytes = FMemory::QuantizeSize(sizeof(FVoxelTerrainWorkReceipt), alignof(FVoxelTerrainWorkReceipt)) +
		FMemory::QuantizeSize(sizeof(FReceiptController), alignof(FReceiptController));
	int32 Dispatched = 0;
	while (!bStopped && Running.Num() < MaximumWorkers && !Pending.IsEmpty() && FPlatformTime::Seconds() < Deadline)
	{
		const double Now = FPlatformTime::Seconds();
		FVoxelTerrainServiceCapacity Capacity;
		Capacity.MaximumWorkers = MaximumWorkers;
		Capacity.RunningWorkers = Running.Num();
		Capacity.NearReservedWorkers = FMath::Min(Budget.CriticalReservedTasks, MaximumWorkers);
		Capacity.bAllowOverdueOpportunity = FrameContext ? FrameContext->IsOverdueOpportunityAvailable() :
			bUnframedOverdueOpportunityAvailable;
		Capacity.bPreserveDistanceOrder = false;
		for (const FRunning& Task : Running)
		{
			Capacity.RunningNearWorkers += Task.bServiceNear ? 1 : 0;
		}
		WorkerCandidates.Reset();
		// 同一轮选取过程中正在运行的任务不变，每种任务只计算一次并发门槛。
		TOptional<bool> KindSlots[FVoxelTaskDiagnostics::KindCapacity];
		bool bHasRunnableCandidate = false;
		double OldestRunnableWaitSeconds = 0.0;
		for (int32 Index = 0; Index < Pending.Num(); ++Index)
		{
			FVoxelTaskRequest& Request = Pending[Index];
			if (Request.bReceiptCapacityBlocked)
			{
				const auto Consumer = FVoxelGenerationConsumerKey::Section(StatisticsWorldEpoch, StatisticsOwnerId, 1,
					Request.Stamp.Section, Request.Sequence);
				EVoxelTerrainResourceAdmission Admission;
				uint64 RegistrationVersion = 0;
				const bool bRegistrationWaiting = Request.bReceiptRegistrationBlocked &&
					(!RuntimeResources->TryGetReleaseVersionExcludingOwner(Consumer, RegistrationVersion) ||
						RegistrationVersion <= Request.ReceiptCapacityVersion);
				if (bRegistrationWaiting || !RuntimeResources->TryQueryAcquire(Consumer, EVoxelTerrainResourcePool::Input,
					ReceiptBytes, Admission, 0, Request.ReceiptRequiredInputBytes,
					Request.ReceiptRequiredLeaseCount) || Admission == EVoxelTerrainResourceAdmission::CapacityBlocked)
				{
					Request.Blocked |= EVoxelTaskBlockReason::InputMemory;
				}
				else
				{
					Request.bReceiptCapacityBlocked = false;
					Request.bReceiptRegistrationBlocked = false;
				}
			}
			if (ReceiptBlocked.Contains(Request.Sequence) || (ReceiptBlocked.Num() == 64 && !Request.WorkReceipt))
				Request.Blocked = EVoxelTaskBlockReason::Memory;
			auto& KindSlot = KindSlots[static_cast<uint8>(Request.Kind)];
			if (!KindSlot.IsSet()) KindSlot = CanStartKind(Request.Kind);
			if (!KindSlot.GetValue())
			{
				Request.Blocked |= EVoxelTaskBlockReason::LaneSlots;
			}
			const FVoxelTerrainServicePriority Priority = ResolveServicePriority(Request);
			if (!HasCompletionCapacity(Priority.Band))
			{
				Request.Blocked |= EVoxelTaskBlockReason::CompletionBackpressure;
			}
			if (ReservedBytes > Budget.MaxReservedBytes || Request.ReservedBytes > Budget.MaxReservedBytes - ReservedBytes)
			{
				Request.Blocked = static_cast<EVoxelTaskBlockReason>(static_cast<uint16>(Request.Blocked) |
					static_cast<uint16>(EVoxelTaskBlockReason::Memory));
			}
			if (Request.Sequence > BlockRefreshSequence)
			{
				Request.Blocked = EVoxelTaskBlockReason::RetryDelay;
			}
			const bool bRunnable = Request.Blocked == EVoxelTaskBlockReason::None;
			if (!bRunnable && (!Budget.bBorrowIdleKindSlots || Request.Blocked != EVoxelTaskBlockReason::LaneSlots))
			{
				continue;
			}
			if (bRunnable && Request.FirstRunnableSeconds < 0.0)
			{
				Request.FirstRunnableSeconds = Now;
			}
			if (bRunnable)
			{
				bHasRunnableCandidate = true;
				OldestRunnableWaitSeconds = FMath::Max(OldestRunnableWaitSeconds, Now - Request.FirstRunnableSeconds);
			}
			FVoxelTerrainServiceCandidate& Candidate = WorkerCandidates.AddDefaulted_GetRef();
			Candidate.Index = Index;
			Candidate.Priority = Priority;
			Candidate.FirstQueuedSeconds = FMath::Max(0.0, Request.FirstRunnableSeconds);
			Candidate.Sequence = Request.Sequence;
			const double* Estimate = WorkerCostEstimates.Find(Request.Kind);
			Candidate.EstimatedMicroseconds = Estimate ? *Estimate : 1000.0;
			Candidate.bRunnable = bRunnable;
			Candidate.bPublicationContinuation = Request.bPublicationContinuation;
		}
		FVoxelTerrainServiceCharge Charge;
		bool bBorrowedKindSlot = false;
		int32 BestIndex = WorkerSelection.Select(WorkerCandidates, Capacity, Now, Charge);
		if (BestIndex == INDEX_NONE && Budget.bBorrowIdleKindSlots && !bHasRunnableCandidate)
		{
			for (FVoxelTerrainServiceCandidate& Candidate : WorkerCandidates)
			{
				FVoxelTaskRequest& Request = Pending[Candidate.Index];
				Candidate.bRunnable = true;
				if (Request.FirstRunnableSeconds < 0.0)
				{
					Request.FirstRunnableSeconds = Now;
				}
				Candidate.FirstQueuedSeconds = Request.FirstRunnableSeconds;
				OldestRunnableWaitSeconds = FMath::Max(OldestRunnableWaitSeconds, Now - Request.FirstRunnableSeconds);
			}
			BestIndex = WorkerSelection.Select(WorkerCandidates, Capacity, Now, Charge);
			if (BestIndex != INDEX_NONE)
			{
				Pending[BestIndex].Blocked = EVoxelTaskBlockReason::None;
				bBorrowedKindSlot = true;
			}
		}
		if (BestIndex == INDEX_NONE)
		{
			break;
		}
		if (Statistics && !Pending[BestIndex].WorkReceipt)
		{
			const auto Consumer = FVoxelGenerationConsumerKey::Section(StatisticsWorldEpoch, StatisticsOwnerId, 1,
				Pending[BestIndex].Stamp.Section, Pending[BestIndex].Sequence);
			const uint64 BeforeReceiptAdmission = RuntimeResources->ReleaseVersionExcludingOwner(Consumer);
			const uint64 RequiredReceiptInputBytes = StatisticsRootInputBytes + Statistics->GetStorageReservationBytes();
			const int32 RequiredReceiptLeaseCount = 1 + Statistics->GetStorageReservationLeaseCount();
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
			const auto ReceiptAdmission = RuntimeResources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, ReceiptBytes, Lease, 0,
				RequiredReceiptInputBytes, RequiredReceiptLeaseCount);
			if (ReceiptAdmission != EVoxelTerrainResourceAdmission::Granted)
			{
				WorkerSelection.RefundBeforeStart(Charge.Serial);
				Pending[BestIndex].Blocked = ReceiptAdmission == EVoxelTerrainResourceAdmission::InvalidRequest ?
					EVoxelTaskBlockReason::TerminalFailure : ReceiptAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
					EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory;
				if (ReceiptAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable || ReceiptAdmission == EVoxelTerrainResourceAdmission::InvalidRequest)
				{
					FVoxelTaskRequest Rejected = MoveTemp(Pending[BestIndex]);
					Pending.RemoveAtSwap(BestIndex, 1, EAllowShrinking::No);
					ChangedQueueAdmission();
					QueuedInputBytes -= Rejected.InputBytes;
					RemoveActive(Rejected.Stamp, Rejected.Kind, Rejected.WorkClass, false);
					AdmissionAttempts.FindChecked({Rejected.Kind, Rejected.Stamp}).Blocked = Rejected.Blocked;
					const EVoxelTaskBlockReason Failure = Rejected.Blocked;
					QueueCanceled(MoveTemp(Rejected), Failure);
					continue;
				}
				Pending[BestIndex].bReceiptCapacityBlocked = true;
				Pending[BestIndex].bReceiptRegistrationBlocked = false;
				Pending[BestIndex].ReceiptCapacityVersion = BeforeReceiptAdmission;
				Pending[BestIndex].ReceiptRequiredInputBytes = RequiredReceiptInputBytes;
				Pending[BestIndex].ReceiptRequiredLeaseCount = RequiredReceiptLeaseCount;
				ReceiptBlocked.Add(Pending[BestIndex].Sequence);
				continue;
			}
			auto Receipt = TSharedPtr<FVoxelTerrainWorkReceipt, ESPMode::ThreadSafe>(
				new FVoxelTerrainWorkReceipt(Statistics.ToSharedRef(), Lease), FReceiptDeleter{Lease});
			if (!Receipt->IsRegistered())
			{
				WorkerSelection.RefundBeforeStart(Charge.Serial);
				Pending[BestIndex].Blocked = EVoxelTaskBlockReason::Memory;
				Pending[BestIndex].bReceiptCapacityBlocked = true;
				Pending[BestIndex].bReceiptRegistrationBlocked = true;
				Pending[BestIndex].ReceiptCapacityVersion = BeforeReceiptAdmission;
				Pending[BestIndex].ReceiptRequiredInputBytes = RequiredReceiptInputBytes;
				Pending[BestIndex].ReceiptRequiredLeaseCount = RequiredReceiptLeaseCount;
				ReceiptBlocked.Add(Pending[BestIndex].Sequence);
				continue;
			}
			Pending[BestIndex].WorkReceipt = MoveTemp(Receipt);
		}
		// 已接纳任务只消费原授额；调度与续跑不再向 Geometry 账本索取执行容量。
		check(!ControlConsumer.IsValid() || Pending[BestIndex].ExecutionReservation);
		if (FrameContext && FrameContext->GetFrameCounter() % 240 == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel worker dispatch: kind=%d band=%d distance=%.3f runnableWaitSeconds=%.6f oldestRunnableWaitSeconds=%.6f overdue=%d pending=%d workers=%d/%d preserveDistanceOrder=%d"),
				int32(Pending[BestIndex].Kind), int32(Charge.Band), Pending[BestIndex].DistanceScore,
				Now - Pending[BestIndex].FirstRunnableSeconds, OldestRunnableWaitSeconds, Charge.bOverdueOpportunity,
				Pending.Num(), Running.Num(), MaximumWorkers, Capacity.bPreserveDistanceOrder);
		}
		if (Charge.bOverdueOpportunity)
		{
			if (FrameContext) FrameContext->ConsumeOverdueOpportunity();
			else bUnframedOverdueOpportunityAvailable = false;
		}
		FVoxelTaskRequest Request = MoveTemp(Pending[BestIndex]);
		Pending.RemoveAtSwap(BestIndex, 1, EAllowShrinking::No);
		ChangedQueueAdmission();
		QueuedInputBytes -= Request.InputBytes;
		ReservedBytes += Request.ReservedBytes;
		FRunning RunningTask;
		RunningTask.Stamp = Request.Stamp;
		RunningTask.Kind = Request.Kind;
		RunningTask.WorkClass = Request.WorkClass;
		RunningTask.SourcePriority = Request.SourcePriority;
		RunningTask.TerrainStage = Request.TerrainStage;
		RunningTask.bPublicationContinuation = Request.bPublicationContinuation;
		RunningTask.bTerrainDataOnly = Request.bTerrainDataOnly;
		RunningTask.DistanceScore = Request.DistanceScore;
		RunningTask.ForwardScore = Request.ForwardScore;
		RunningTask.SourceStableKey = Request.SourceStableKey;
		RunningTask.ServiceBand = Request.ServiceBand;
		RunningTask.ExecutionBand = Charge.Band;
		++OutstandingCompletionsByBand[int32(Charge.Band)];
		RunningTask.ServiceChargeSerial = Charge.Serial;
		RunningTask.bServiceNear = FVoxelTerrainWorkSelection::IsNear(Charge.Band);
		RunningTask.Sequence = Request.Sequence;
		RunningTask.QueuedAt = Request.QueuedAt;
		RunningTask.ReservedBytes = Request.ReservedBytes;
		RunningTask.ExecutionReservation = MoveTemp(Request.ExecutionReservation);
		if (RunningTask.ExecutionReservation)
		{
			const auto& Reservation = RunningTask.ExecutionReservation;
			check(Reservation->Consumer == ResolveNativeConsumer(Request));
			RunningTask.BudgetErrorBytes = Reservation->ErrorBytes;
			RunningTask.SlotLease = Reservation->MetadataLease;
			RunningTask.NativeLease = Reservation->NativeLease;
			RunningTask.Slot = TSharedPtr<FSlot, ESPMode::ThreadSafe>(Reservation, &Reservation->Slot);
		}
		else
		{
			// 无控制账本的被动选择夹具保留原执行方式。
			RunningTask.Slot = MakeShared<FSlot, ESPMode::ThreadSafe>();
			RunningTask.Slot->BudgetError.GetCharArray().Reserve(UE_ARRAY_COUNT(TaskBudgetError));
			RunningTask.Slot->BudgetError.GetCharArray().Append(TaskBudgetError, UE_ARRAY_COUNT(TaskBudgetError));
		}
		RunningTask.Slot->Cancel.Store(false);
		RunningTask.Slot->WorkReceipt = Request.WorkReceipt;
		if (Request.bResumable) RunningContinuationInputBytes += Request.InputBytes;
		RunningTask.Slot->Request = MoveTemp(Request);
		FTaskBody Body{RunningTask.Slot, RunningTask.Stamp};
		if (RunningTask.ExecutionReservation && RunningTask.ExecutionReservation->bUseDedicatedWorker)
		{
			if (bInitialGeneration && RunningTask.Kind == EVoxelTaskKind::BuildGenerationPlan)
				Body.InitialPlanSpareCapacity = &bInitialPlanSpareCapacity;
			const auto& Pool = GetSchedulerAllocation(*this).TerrainWorkers;
			check(Pool);
			auto* Work = new FVoxelTaskExecutionReservation::FQueuedTerrainWork(MoveTemp(Body), Pool.Get());
			static_cast<UE::Tasks::FTask&>(RunningTask.Task) = Work->Completion;
			Pool->AddQueuedWork(Work);
		}
		else
		{
			RunningTask.Task.Launch(UE_SOURCE_LOCATION, MoveTemp(Body), UE::Tasks::ETaskPriority::Normal);
		}
		if (bBorrowedKindSlot)
		{
			++Diagnostics.BorrowedKindSlots;
		}
		check(Running.Num() < Running.Max());
		Running.Add(
			MoveTemp(RunningTask));
		++Dispatched;
	}
	// 只发布当前调度器已清空待派队列且仍留有执行名额的观察；工作线程不读取 GT 容器。
	bInitialPlanSpareCapacity.Store(bInitialGeneration && FrameContext && !bStopped &&
		Pending.IsEmpty() && Running.Num() < MaximumWorkers);
	return Dispatched;
}

void FVoxelTaskScheduler::FEnqueueBatch::DispatchInitialWave(const double InAdmissionDeadline)
{
	if (!bActive || bInitialWaveAttempted || !Scheduler.bInitialGeneration || !Scheduler.FrameContext ||
		Scheduler.EnqueueBatchDepth != 1 || !Scheduler.bBatchPumpRequested || Scheduler.bStopped)
	{
		return;
	}
	const int32 MaximumWorkers = FMath::Min(Scheduler.Budget.MaxConcurrentTasks,
		Scheduler.FrameContext->GetAllocation().MaximumWorkers);
	const int32 WaveSize = FMath::Max(1, MaximumWorkers / 2);
	if (Scheduler.Pending.Num() < WaveSize)
	{
		return;
	}
	int32 RunningWorkers = 0;
	for (const FRunning& Task : Scheduler.Running)
	{
		RunningWorkers += int32(!Task.Task.CanRetire());
	}
	const double Started = FPlatformTime::Seconds();
	if (RunningWorkers >= MaximumWorkers || Started >= InAdmissionDeadline)
	{
		return;
	}
	bInitialWaveAttempted = true;
	// 先派发已接纳的一批，让线程池执行与剩余事实注册重叠。批次结束后再派发余下请求。
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_InitialPlanAdmissionWave);
	TGuardValue<int32> DispatchOutsideBatch(Scheduler.EnqueueBatchDepth, 0);
	Scheduler.Diagnostics.InitialAdmissionWaveDispatches +=
		Scheduler.Pump(FMath::Lerp(Started, InAdmissionDeadline, 0.25));
}

void FVoxelTaskScheduler::BeginEnqueueBatch()
{
	check(IsInGameThread());
	check(EnqueueBatchDepth < MAX_int32);
	++EnqueueBatchDepth;
}

void FVoxelTaskScheduler::EndEnqueueBatch()
{
	check(IsInGameThread());
	check(EnqueueBatchDepth > 0);
	--EnqueueBatchDepth;
	if (EnqueueBatchDepth == 0 && bBatchPumpRequested)
	{
		bBatchPumpRequested = false;
		if (!bStopped)
		{
			Pump();
			FlushSectionIdleNotifications();
		}
	}
}

void FVoxelTaskScheduler::QueueCanceled(
	FVoxelTaskRequest&& InRequest, const EVoxelTaskBlockReason InFailure, const bool bInAdmissionDisplaced)
{
	FCompleted Completed;
	Completed.Result.WorkReceipt = InRequest.WorkReceipt;
	Completed.Result.ExecuteMilliseconds = InRequest.AccumulatedExecuteMilliseconds;
	if (Completed.Result.WorkReceipt) Completed.Result.WorkReceipt->Complete(InRequest.AccumulatedExecuteMilliseconds);
	Completed.WorkClass = InRequest.WorkClass;
	Completed.TerrainStage = InRequest.TerrainStage;

	Completed.Result.Stamp =
		InRequest.Stamp;

	Completed.Result.Kind =
		InRequest.Kind;

	Completed.Result.bCanceled =
		InFailure == EVoxelTaskBlockReason::None;
	Completed.Result.bAdmissionDisplaced = bInAdmissionDisplaced;
	if (!Completed.Result.bCanceled)
	{
		const TCHAR* Error = InFailure == EVoxelTaskBlockReason::Oversized ? TaskReceiptCapacityError : TaskReceiptRequestError;
		// 入队时已为错误正文授额；拒绝开工也必须沿同一结果通道返回确定性失败。
		if (InRequest.ExecutionReservation)
		{
			auto& ErrorBuffer = InRequest.ExecutionReservation->Slot.BudgetError;
			ErrorBuffer.Reset();
			const int32 Length = FCString::Strlen(Error) + 1;
			check(ErrorBuffer.GetCharArray().Max() >= Length);
			ErrorBuffer.GetCharArray().Append(Error, Length);
			Completed.Result.Error = MoveTemp(ErrorBuffer);
			Completed.Result.InputResourceLease = InRequest.ExecutionReservation->Slot.BudgetErrorLease;
		}
		else
		{
			Completed.Result.Error = Error;
		}
	}

	// 未开工的取消任务不再使用生成输入；保留结果和Apply通知即可。
	InRequest.ReleaseExecutionBindings();
	Completed.Request = MoveTemp(InRequest);

	check(Canceled.Num() < Canceled.Max());
	Canceled.Add(
		MoveTemp(Completed));
}

void FVoxelTaskScheduler::AddActive(
	const FVoxelTaskStamp& InStamp,
	const EVoxelTaskKind InKind,
	const EVoxelWorkClass InWorkClass)
{
	ActiveKeys.Add({
		InKind,
		InStamp
	});

	if (UsesSectionKey(InKind))
	{
		++SectionTaskCounts.
			FindOrAdd(
				InStamp.Section);
	}

	if (InWorkClass ==
		EVoxelWorkClass::Critical)
	{
		++CriticalTaskCount;
	}
}

void FVoxelTaskScheduler::RemoveActive(
	const FVoxelTaskStamp& InStamp,
	const EVoxelTaskKind InKind,
	const EVoxelWorkClass InWorkClass,
	const bool bForgetAdmission)
{
	if (bForgetAdmission)
	{
		RemoveAdmission({InKind, InStamp});
	}
	ActiveKeys.Remove({
		InKind,
		InStamp
	});

	if (UsesSectionKey(InKind))
	{
		if (int32* Count =
			SectionTaskCounts.Find(
				InStamp.Section))
		{
			--(*Count);

			if (*Count <= 0)
			{
				SectionTaskCounts.Remove(
					InStamp.Section);
				check(SectionIdleNotifications.Num() < SectionIdleNotifications.Max());
				SectionIdleNotifications.AddUnique(InStamp.Section);
			}
		}
	}

	if (InWorkClass ==
		EVoxelWorkClass::Critical)
	{
		CriticalTaskCount =
			FMath::Max(
				0,
				CriticalTaskCount - 1);
	}
}

void FVoxelTaskScheduler::RecordCompletedResult(
	const FVoxelTaskResult& InResult)
{
	FVoxelTaskKindDiagnostics& Kind =
		Diagnostics.ByKind.
			FindOrAdd(
				InResult.Kind);

	++Kind.Completed;

	if (InResult.bCanceled)
	{
		++Kind.Canceled;
	}
	else if (!InResult.bSuccess)
	{
		++Kind.Failed;
	}

	Kind.TotalQueueMilliseconds +=
		InResult.QueueMilliseconds;

	Kind.TotalExecuteMilliseconds +=
		InResult.ExecuteMilliseconds;

	Kind.TotalApplyMilliseconds +=
		InResult.ApplyMilliseconds;

	Kind.MaximumQueueMilliseconds =
		FMath::Max(
			Kind.MaximumQueueMilliseconds,
			InResult.QueueMilliseconds);

	Kind.MaximumExecuteMilliseconds =
		FMath::Max(
			Kind.MaximumExecuteMilliseconds,
			InResult.ExecuteMilliseconds);

	Kind.MaximumApplyMilliseconds =
		FMath::Max(
			Kind.MaximumApplyMilliseconds,
			InResult.ApplyMilliseconds);
}
