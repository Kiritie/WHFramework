#include "Voxel/Generation/VoxelGenerationPlanCoordinator.h"

#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"

struct FVoxelGenerationPlanCoordinator::FCoverageBatch
{
	static constexpr int32 MaximumKeys = 8;
	struct FEntry
	{
		FVoxelGenerationPlanDependency Dependency;
		FGuid Node;
		FVoxelGenerationConsumerKey Consumer;
		TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> Retention;
		TAtomic<bool> Canceled{false};
		bool bAttempted = false;
		bool bPublished = false;
	};

	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	// The coordinator owns this list on the game thread. A worker only touches its fixed entries.
	TSharedPtr<FCoverageBatch, ESPMode::ThreadSafe> Next;
	FCoverageBatch* Previous = nullptr;
	FVoxelTaskStamp Stamp;
	uint64 CacheGeneration = 0;
	FEntry Entries[MaximumKeys];
	int32 Count = 0;
};

int32 FVoxelGenerationPlanCoordinator::TryQueueCoverageBatch(const FVoxelGenerationPlanDependency& InFirst,
	FState& InState, const int32 InMaximumAdditional, const double InDeadline)
{
	const auto CanBatch = [](const FState& State)
	{
		return !State.bInFlight && State.State == EVoxelPlanDependencyState::Missing && !State.AttemptId &&
			!State.PendingRequest.IsSet() && !State.bPrerequisiteRetentionPending && State.PrerequisiteRetention.IsValid();
	};
	if (InMaximumAdditional <= 0 || !Cache->GetResources() || !CanBatch(InState) ||
		!Scheduler.HasCompletionCapacity(InState.ServicePriority.Band)) return 0;
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanCoverageBatchAdmission);
	struct FCandidates
	{
		const FVoxelGenerationPlanDependency* Keys[FCoverageBatch::MaximumKeys];
		FState* States[FCoverageBatch::MaximumKeys];
		int32 Count = 0;
	};
	FCandidates Candidates;
	Candidates.Keys[0] = &InFirst;
	Candidates.States[0] = &InState;
	Candidates.Count = 1;
	FGuid Node = Storage->AdmissionHead;
	const int32 Limit = 1 + FMath::Min(InMaximumAdditional, FCoverageBatch::MaximumKeys - 1);
	// Do not take a different service band's head or a partially resumed dependency's turn.
	while (Node.IsValid() && Candidates.Count < Limit && FPlatformTime::Seconds() < InDeadline)
	{
		const auto& Key = Storage->PriorityFacts.FindChecked(Node);
		auto& State = Storage->States.FindChecked(Key);
		if (Key.Kind != EVoxelGenerationPlanKind::Hydrology || !CanBatch(State) ||
			State.ServicePriority.Band != InState.ServicePriority.Band || State.WorkClass != InState.WorkClass ||
			(State.Donations.IsEmpty() && !PriorityGraph.HasConsumers(Node)) ||
			PriorityGraph.GetDependencyCount(Node) != State.Prerequisites.Num() || IsCached(Key) ||
			FindMissingPrerequisite(State)) break;
		Candidates.Keys[Candidates.Count] = &Key;
		Candidates.States[Candidates.Count++] = &State;
		Node = State.NextAdmission;
	}
	if (Candidates.Count < 2) return 0;

	FVoxelGenerationRequiredCapacity Required;
	FString Error;
	{
		FVoxelGenerationRequiredSourceScope RootSources(&Resources.Get(), this, &VisitControlSources);
		FVoxelGenerationRequiredSourceScope MemberSources(&Resources.Get(), &Candidates,
			[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
			{
				const auto& Items = *static_cast<const FCandidates*>(Context);
				for (int32 Index = 0; Index < Items.Count; ++Index)
				{
					const auto& State = *Items.States[Index];
					FVoxelGenerationRequiredSourceScope::VisitLease(State.PrerequisitesLease.Get(), Visit);
					FVoxelGenerationRequiredSourceScope::VisitLease(State.DonationsLease.Get(), Visit);
					FVoxelGenerationRequiredSourceScope::VisitLease(&State.PrerequisiteRetention->GetResourceLease().Get(), Visit);
				}
			});
		if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, Required, Error)) return 0;
	}
	check(NextAttemptId < MAX_uint64 - FCoverageBatch::MaximumKeys - 1);
	const auto MakeConsumer = [this](const FIntVector& Section, const uint64 Serial)
	{
		return FVoxelGenerationConsumerKey{EVoxelGenerationConsumerKind::WorldFact, WorldEpoch, EnvironmentOwnerId,
			EnvironmentOwnerIncarnation, EVoxelGenerationSpatialKind::Section, Section, Section, Serial};
	};
	FVoxelTaskRequest Request;
	Request.Kind = EVoxelTaskKind::BuildGenerationPlan;
	Request.TerrainStage = 0;
	Request.Stamp = MakeTaskStamp(InFirst, ++NextAttemptId);
	Request.Stamp.Revision = CoverageBatchRevision;
	Request.GenerationConsumer = MakeConsumer(Request.Stamp.Section, Request.Stamp.Token);
	Request.WorkClass = InState.WorkClass;
	const auto* Priority = &InState.ServicePriority;
	for (int32 Index = 1; Index < Candidates.Count; ++Index)
	{
		const auto& Other = Candidates.States[Index]->ServicePriority;
		if (FVoxelTerrainWorkSelection::HigherPriority(Other, *Priority)) Priority = &Other;
	}
	Request.SourcePriority = Priority->SourcePriority;
	Request.DistanceScore = Priority->DistanceCells;
	Request.ForwardScore = Priority->ForwardScore;
	Request.SourceStableKey = Priority->SourceStableKey;
	Request.ServiceBand = Priority->Band;
	Request.FirstRunnableSeconds = FPlatformTime::Seconds();
	for (int32 Index = 0; Index < Candidates.Count; ++Index)
	{
		const double First = Candidates.States[Index]->AttemptFirstRunnableSeconds;
		if (First >= 0.0) Request.FirstRunnableSeconds = FMath::Min(Request.FirstRunnableSeconds, First);
	}
	Request.InputBytes = VoxelBoundedAllocation::WorkerSharedBytes<FCoverageBatch>();
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	if (Resources->TryAcquire(Request.GenerationConsumer, EVoxelTerrainResourcePool::Input, Request.InputBytes, Lease,
		0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount) != EVoxelTerrainResourceAdmission::Granted) return 0;
	auto Batch = VoxelBoundedAllocation::MakeWorkerShared<FCoverageBatch>(Lease);
	Batch->Lease = MoveTemp(Lease);
	Batch->Stamp = Request.Stamp;
	Batch->CacheGeneration = Cache->GetHydrologyGeneration();
	Batch->Count = Candidates.Count;
	for (int32 Index = 0; Index < Batch->Count; ++Index)
	{
		auto& Entry = Batch->Entries[Index];
		Entry.Dependency = *Candidates.Keys[Index];
		Entry.Node = Candidates.States[Index]->PriorityNode;
		Entry.Retention = Candidates.States[Index]->PrerequisiteRetention;
		Entry.Consumer = MakeConsumer(Entry.Dependency.Coordinate(), ++NextAttemptId);
	}
	const auto BindingResources = Scheduler.GetTerrainResources();
	if (&BindingResources.Get() == &Resources.Get())
	{
		if (Required.Bytes[int32(EVoxelTerrainResourcePool::Input)] > MAX_uint64 - Batch->Lease->Bytes() ||
			Required.LeaseCount == MAX_int32) return 0;
		Request.SetRequiredBindingInput(Required.Bytes[int32(EVoxelTerrainResourcePool::Input)] + Batch->Lease->Bytes(), Required.LeaseCount + 1);
	}
	if (!Request.BindExecute(BindingResources, Request.GenerationConsumer,
		[Batch, CapturedCache = Cache, CapturedConfig = Config](const TAtomic<bool>& Cancel)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyCoverageKeyBatch);
			auto* Ledger = CapturedCache->GetResources().Get();
			FVoxelGenerationRequiredSourceScope Inputs(Ledger, Batch.Get(),
				[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
				{
					const auto& Group = *static_cast<const FCoverageBatch*>(Context);
					FVoxelGenerationRequiredSourceScope::VisitLease(Group.Lease.Get(), Visit);
					for (int32 Index = 0; Index < Group.Count; ++Index)
						FVoxelGenerationRequiredSourceScope::VisitLease(&Group.Entries[Index].Retention->GetResourceLease().Get(), Visit);
				});
			FVoxelGenerationRequiredSourceScope ConfigInputs(Ledger, CapturedConfig->InputLease.Get());
			FVoxelGenerationRequiredSourceScope RecipeInputs(Ledger, CapturedConfig->RecipeInputLease.Get());
			const double Deadline = FPlatformTime::Seconds() + 0.002;
			for (int32 Index = 0; Index < Batch->Count && !Cancel.Load(); ++Index)
			{
				if (Index && FPlatformTime::Seconds() >= Deadline) break;
				auto& Entry = Batch->Entries[Index];
				if (Entry.Canceled.Load()) continue;
				Entry.bAttempted = true;
				FVoxelGenerationConsumerScope Source(Entry.Consumer);
				FVoxelGenerationPlanningReadScope Reads(nullptr, nullptr, &Entry.Canceled, &Entry.Consumer, false);
				Entry.bPublished = CapturedCache->TryPublishReadyHydrologyCoverage(Entry.Dependency.HydrologyKey,
					CapturedConfig.Get(), Batch->CacheGeneration, Entry.Canceled, Cancel);
			}
			FVoxelTaskResult Result;
			Result.bSuccess = true;
			return Result;
		}, Error)) return 0;
	const TWeakPtr<FStorage, ESPMode::ThreadSafe> WeakStorage(Storage);
	if (!Request.BindApply(BindingResources, Request.GenerationConsumer,
		[this, WeakStorage, Batch](FVoxelTaskResult&& Result)
		{
			const auto Active = WeakStorage.Pin();
			if (Active && Active->Owner == this) FinishCoverageBatch(*Batch, &Result);
		}, Error)) return 0;

	Batch->Next = Storage->CoverageBatches;
	if (Batch->Next) Batch->Next->Previous = Batch.Get();
	Storage->CoverageBatches = Batch;
	for (int32 Index = 0; Index < Batch->Count; ++Index)
	{
		auto& State = *Candidates.States[Index];
		UnlinkPendingAdmission(State);
		State.CoverageBatch = Batch.Get();
		State.AttemptId = Batch->Entries[Index].Consumer.RequestSerial;
		State.AttemptFirstRunnableSeconds = Request.FirstRunnableSeconds;
		State.bInFlight = true;
		State.State = EVoxelPlanDependencyState::Queued;
	}
	// Enqueue may synchronously notify other owners. Do not dereference candidate state after it.
	const int32 Count = Batch->Count;
	if (!Scheduler.Enqueue(MoveTemp(Request)))
	{
		const auto Active = WeakStorage.Pin();
		if (Active && Active->Owner == this) FinishCoverageBatch(*Batch, nullptr);
		Scheduler.CancelTask(EVoxelTaskKind::BuildGenerationPlan, Batch->Stamp);
	}
	return Count;
}

void FVoxelGenerationPlanCoordinator::FinishCoverageBatch(FCoverageBatch& Batch, FVoxelTaskResult* Result)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanCoverageBatchNotify);
	check(IsInGameThread() && Storage);
	const auto Active = Storage;
	if (Batch.Next) Batch.Next->Previous = Batch.Previous;
	if (Batch.Previous) Batch.Previous->Next = MoveTemp(Batch.Next);
	else Storage->CoverageBatches = MoveTemp(Batch.Next);
	Batch.Previous = nullptr;
	bool bUsed = false;
	for (int32 Index = 0; Index < Batch.Count && Storage == Active; ++Index)
	{
		const auto& Entry = Batch.Entries[Index];
		auto* State = Storage->States.Find(Entry.Dependency);
		if (!State || State->PriorityNode != Entry.Node || State->AttemptId != Entry.Consumer.RequestSerial ||
			State->CoverageBatch != &Batch) continue;
		State->CoverageBatch = nullptr;
		State->bInFlight = false;
		if (State->Donations.IsEmpty() && !PriorityGraph.HasConsumers(State->PriorityNode))
		{
			// No per-key scheduler request or resumable owner was created for this completed batch entry.
			State->AttemptId = 0;
			State->State = EVoxelPlanDependencyState::Missing;
			ForgetFact(Entry.Dependency);
			continue;
		}
		const bool bCurrent = Result && !Result->bCanceled && !Entry.Canceled.Load() &&
			Cache->GetHydrologyGeneration() == Batch.CacheGeneration && Cache->GetPlanAvailabilityRevision() != 0;
		if (bCurrent && Entry.bPublished && IsCached(Entry.Dependency))
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanCoverageBatchKeyReady);
			bUsed = true;
			State->State = EVoxelPlanDependencyState::Ready;
			State->Error.Reset();
			WakeConsumers(Entry.Dependency);
		}
		else
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanCoverageBatchKeyDeferred);
			// This individual key keeps its existing prerequisites and first-runnable time. Discover
			// evicted/missing inputs or a new capacity wait on its normal, keyed continuation.
			State->State = EVoxelPlanDependencyState::Missing;
			const bool bUnstarted = bCurrent && !Entry.bAttempted;
			if (bUnstarted) State->AttemptId = 0;
			State->bAttemptPendingAdmission = !bUnstarted;
			LinkPendingAdmission(*State);
		}
	}
	if (bUsed) Result->MarkWorkUsed();
}

bool FVoxelGenerationPlanCoordinator::CancelCoverageMember(const FState& State, FVoxelTaskStamp* OutEmptyBatch)
{
	auto* Batch = State.CoverageBatch;
	if (!Batch) return false;
	bool bHasDemand = false;
	for (int32 Index = 0; Index < Batch->Count; ++Index)
	{
		auto& Entry = Batch->Entries[Index];
		if (Entry.Consumer.RequestSerial == State.AttemptId)
		{
			Entry.Canceled.Store(true);
			Storage->bQueuedPrioritiesDirty = true;
		}
		else bHasDemand |= !Entry.Canceled.Load();
	}
	if (!bHasDemand && OutEmptyBatch) *OutEmptyBatch = Batch->Stamp;
	return true;
}

void FVoxelGenerationPlanCoordinator::GetCoverageBatchPriority(const FVoxelTaskStamp& Stamp, EVoxelWorkClass& OutClass,
	FVoxelTerrainServicePriority& OutPriority) const
{
	for (const auto* Batch = Storage->CoverageBatches.Get(); Batch; Batch = Batch->Next.Get())
	{
		if (Batch->Stamp.Token != Stamp.Token) continue;
		bool bFound = false;
		for (int32 Index = 0; Index < Batch->Count; ++Index)
		{
			const auto& Entry = Batch->Entries[Index];
			if (Entry.Canceled.Load()) continue;
			const auto* State = Storage->States.Find(Entry.Dependency);
			if (!State || State->CoverageBatch != Batch || State->AttemptId != Entry.Consumer.RequestSerial) continue;
			if (!bFound || FVoxelTerrainWorkSelection::HigherPriority(State->ServicePriority, OutPriority))
			{
				bFound = true;
				OutPriority = State->ServicePriority;
				OutClass = State->WorkClass;
			}
		}
		return;
	}
}
