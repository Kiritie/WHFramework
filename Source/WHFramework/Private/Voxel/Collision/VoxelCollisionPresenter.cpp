#include "Voxel/Collision/VoxelCollisionPresenter.h"

#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "EngineGlobals.h"
#include "GameFramework/Actor.h"
#include "Misc/ScopeExit.h"
#include "Physics/PhysicsInterfaceCore.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodySetup.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "PBDRigidsSolver.h"
#include "Chaos/SimCallbackObject.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Components/VoxelCollisionComponent.h"
#include "Voxel/Collision/VoxelPhysicsRetirement.h"
#include "Voxel/Collision/VoxelCollisionBodyIndex.h"
#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "Voxel/Network/VoxelOverlayReplica.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/VoxelModule.h"

struct FVoxelCollisionEvidenceNode
{
	TSharedPtr<const FVoxelCollisionEvidenceNode, ESPMode::ThreadSafe> Children[8];
	TOptional<FVoxelPhysicsReceipt> Receipt;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	FIntVector Prefix = FIntVector::ZeroValue;
	int32 BranchBit = INDEX_NONE;
};

struct FVoxelCollisionPresenter::FPhysicsSyncCommand
{
	TSharedPtr<FPhysicsSync, ESPMode::ThreadSafe> Sync;
	Chaos::FPBDRigidsSolver* Solver = nullptr;
	TSharedPtr<FVoxelPhysicsRetirementTicket, ESPMode::ThreadSafe> Ticket;

	void operator()() const
	{
		if (Sync->bComplete.Load()) return;
		Sync->Step.Store(Solver->GetCurrentFrame());
		Sync->bCommitted.Store(!Ticket || Ticket->ConfirmPhysicsCommitted(*Solver));
		Sync->bComplete.Store(true);
	}
};

struct FVoxelCollisionPresenter::FControlState
{
	TVoxelCollisionBodyIndex<FBodyRecord> Index;
	FBodyRecord* ActiveHead = nullptr;
	FBodyRecord* ActiveCursor = nullptr;
	int32 ActiveCount = 0;

#if !UE_BUILD_SHIPPING
	struct FServiceWindow
	{
		uint64 Ticks = 0;
		uint64 Scans[4] = {};
		uint64 Candidates[4] = {};
		uint64 WaitingCook = 0;
		uint64 WaitingPhysics = 0;
		uint64 WaitingFineGeometry = 0;
		uint64 AdvanceCalls = 0;
		uint64 EmptySyncBatchedOnRequest = 0;
		uint64 TicksPast16 = 0;
		uint64 ExtraAdvanceCalls = 0;
		uint64 ExitBeforeCollection = 0;
		uint64 ExitAfterCollection = 0;
		uint64 ExitNoCandidate = 0;
		uint64 ExitStepLimit = 0;
		uint64 ExitOther = 0;

		void Accumulate(const FServiceWindow& InWindow)
		{
			Ticks += InWindow.Ticks;
			for (int32 CounterIndex = 0; CounterIndex < 4; ++CounterIndex)
			{
				Scans[CounterIndex] += InWindow.Scans[CounterIndex];
				Candidates[CounterIndex] += InWindow.Candidates[CounterIndex];
			}
			WaitingCook += InWindow.WaitingCook;
			WaitingPhysics += InWindow.WaitingPhysics;
			WaitingFineGeometry += InWindow.WaitingFineGeometry;
			AdvanceCalls += InWindow.AdvanceCalls;
			EmptySyncBatchedOnRequest += InWindow.EmptySyncBatchedOnRequest;
			TicksPast16 += InWindow.TicksPast16;
			ExtraAdvanceCalls += InWindow.ExtraAdvanceCalls;
			ExitBeforeCollection += InWindow.ExitBeforeCollection;
			ExitAfterCollection += InWindow.ExitAfterCollection;
			ExitNoCandidate += InWindow.ExitNoCandidate;
			ExitStepLimit += InWindow.ExitStepLimit;
			ExitOther += InWindow.ExitOther;
		}
	};

	FServiceWindow ServiceWindow;
	uint64 ExactAirGroupsPrepared = 0;
	uint64 SharedMeshGroupsPrepared = 0;
	uint64 SnapshotGroupsSubmitted = 0;
#endif

	void Activate(FBodyRecord& InBody)
	{
		if (InBody.bActive) return;
		InBody.ActiveNext = ActiveHead;
		if (ActiveHead) ActiveHead->ActivePrevious = &InBody;
		ActiveHead = &InBody;
		if (!ActiveCursor) ActiveCursor = &InBody;
		InBody.bActive = true;
		++ActiveCount;
	}

	void Deactivate(FBodyRecord& InBody)
	{
		if (!InBody.bActive) return;
		FBodyRecord* Next = InBody.ActiveNext;
		if (InBody.ActivePrevious) InBody.ActivePrevious->ActiveNext = Next;
		else ActiveHead = Next;
		if (Next) Next->ActivePrevious = InBody.ActivePrevious;
		if (ActiveCursor == &InBody) ActiveCursor = Next ? Next : ActiveHead;
		InBody.ActivePrevious = InBody.ActiveNext = nullptr;
		InBody.bActive = false;
		--ActiveCount;
		check(ActiveCount >= 0 && (ActiveCount != 0 || (!ActiveHead && !ActiveCursor)));
	}

	FBodyRecord* NextActive()
	{
		FBodyRecord* Body = ActiveCursor;
		if (Body) ActiveCursor = Body->ActiveNext ? Body->ActiveNext : ActiveHead;
		return Body;
	}
};

namespace
{
	bool UsesClientFineGeometry(const UVoxelModule& Module)
	{
		const UWorld* World = Module.GetWorld();
		return World && (World->GetNetMode() == NM_Standalone || World->GetNetMode() == NM_Client);
	}

	bool IsCollisionSectionCurrent(const FVoxelSection* InSection, const bool bInFromFineGeometry)
	{
		return InSection && (InSection->Status == EVoxelSectionStatus::DataReady || (bInFromFineGeometry &&
			(InSection->Status == EVoxelSectionStatus::Allocated || InSection->Status == EVoxelSectionStatus::BaseReady)));
	}

	bool HasCollisionGroupSections(const FVoxelWorldRuntime& InRuntime, const FIntVector& InAnchor,
		const bool bInFromFineGeometry)
	{
		for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
		{
			const auto* Data = InRuntime.FindSection(VoxelCollisionGroup::Member(InAnchor, Index));
			if (!IsCollisionSectionCurrent(Data, bInFromFineGeometry)) return false;
		}
		return true;
	}

	bool RequiresImmediateCollision(const FVoxelExactDemand& InDemand)
	{
		return InDemand.bMovementCriticalCollision || InDemand.bWarmupCollision || InDemand.bSimulation;
	}

	using FNodePtr = TSharedPtr<const FVoxelCollisionEvidenceNode, ESPMode::ThreadSafe>;
	uint8 CollisionBranch(const FIntVector& InKey, const int32 InBit)
	{
		return (((uint32(InKey.X) ^ 0x80000000u) >> InBit) & 1u) |
			((((uint32(InKey.Y) ^ 0x80000000u) >> InBit) & 1u) << 1) |
			((((uint32(InKey.Z) ^ 0x80000000u) >> InBit) & 1u) << 2);
	}
	uint64 EvidenceNodeBytes()
	{
		return VoxelBoundedAllocation::WorkerSharedBytes<FVoxelCollisionEvidenceNode>();
	}
	TSharedPtr<FVoxelCollisionEvidenceNode, ESPMode::ThreadSafe> AllocateEvidenceNode(
		const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease)
	{
		auto Lease = InLease->Split(EvidenceNodeBytes());
		check(Lease);
		auto Node = VoxelBoundedAllocation::MakeWorkerShared<FVoxelCollisionEvidenceNode>(Lease);
		Node->Lease = MoveTemp(Lease);
		return Node;
	}

	FNodePtr MakeEvidenceLeaf(const FIntVector& InKey, const FVoxelPhysicsReceipt& InReceipt,
		const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease)
	{
		auto Node = AllocateEvidenceNode(InLease);
		Node->Prefix = InKey;
		Node->Receipt = InReceipt;
		return Node;
	}

	FNodePtr ChangeEvidence(const FNodePtr& InBase, const FIntVector& InKey,
		const TOptional<FVoxelPhysicsReceipt>& InReceipt,
		const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease)
	{
		if (!InBase) return InReceipt.IsSet() ? MakeEvidenceLeaf(InKey, InReceipt.GetValue(), InLease) : nullptr;

		const FIntVector& Prefix = InBase->Prefix;
		const uint32 Difference = (uint32(Prefix.X) ^ uint32(InKey.X)) |
			(uint32(Prefix.Y) ^ uint32(InKey.Y)) | (uint32(Prefix.Z) ^ uint32(InKey.Z));
		const int32 SplitBit = Difference == 0 ? INDEX_NONE : int32(FMath::FloorLog2(Difference));
		if (SplitBit > InBase->BranchBit)
		{
			// A different prefix starts a branch directly at the first differing bit.
			if (!InReceipt.IsSet()) return InBase;
			auto Parent = AllocateEvidenceNode(InLease);
			Parent->Prefix = Prefix;
			Parent->BranchBit = SplitBit;
			Parent->Children[CollisionBranch(Prefix, SplitBit)] = InBase;
			Parent->Children[CollisionBranch(InKey, SplitBit)] = MakeEvidenceLeaf(InKey, InReceipt.GetValue(), InLease);
			return Parent;
		}
		if (InBase->BranchBit == INDEX_NONE)
			return InReceipt.IsSet() ? MakeEvidenceLeaf(InKey, InReceipt.GetValue(), InLease) : nullptr;

		const uint8 Index = CollisionBranch(InKey, InBase->BranchBit);
		const auto& Previous = InBase->Children[Index];
		auto Replacement = ChangeEvidence(Previous, InKey, InReceipt, InLease);
		if (Replacement == Previous) return InBase;
		if (!Replacement)
		{
			const FNodePtr* SoleChild = nullptr;
			for (uint8 Sibling = 0; Sibling < UE_ARRAY_COUNT(InBase->Children); ++Sibling)
			{
				if (Sibling == Index || !InBase->Children[Sibling]) continue;
				if (SoleChild)
				{
					SoleChild = nullptr;
					break;
				}
				SoleChild = &InBase->Children[Sibling];
			}
			if (SoleChild) return *SoleChild;
		}
		auto Node = AllocateEvidenceNode(InLease);
		Node->Prefix = Prefix;
		Node->BranchBit = InBase->BranchBit;
		for (uint8 Child = 0; Child < UE_ARRAY_COUNT(Node->Children); ++Child)
			Node->Children[Child] = Child == Index ? Replacement : InBase->Children[Child];
		return Node;
	}
}

const FVoxelPhysicsReceipt* FVoxelCollisionCoverageSnapshot::Find(const FIntVector& InSection) const
{
	const FVoxelCollisionEvidenceNode* Node = Root.Get();
	while (Node && Node->BranchBit != INDEX_NONE)
		Node = Node->Children[CollisionBranch(InSection, Node->BranchBit)].Get();
	return Node && Node->Prefix == InSection && Node->Receipt.IsSet() ? &Node->Receipt.GetValue() : nullptr;
}

FVoxelCollisionPresenter::FVoxelCollisionPresenter(UVoxelModule& InModule,
	FVoxelTaskScheduler& InScheduler, const uint64 InWorldEpoch)
	: Module(InModule), Scheduler(InScheduler), WorldEpoch(InWorldEpoch)
{
	Selection.BindResources(Scheduler.GetTerrainResources(),
		FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, 1, {}, 1));
}

FVoxelCollisionPresenter::FBodyRecord* FVoxelCollisionPresenter::FindBody(const FIntVector& InSection) const
{
	return Control ? Control->Index.Find(InSection) : nullptr;
}

const FVoxelExactDemand* FVoxelCollisionPresenter::FindCollisionDemand(const FIntVector& InSection,
	const TMap<FIntVector, FVoxelExactDemand>& InPlanned) const
{
	const auto* Movement = Module.FindMovementCollisionDemand(InSection);
	const auto* Planned = InPlanned.Find(InSection);
	if (!Movement) return Planned;
	if (Planned && (Planned->bCollision || Planned->bWarmupCollision) &&
		Planned->ServicePriority.SourceStableKey != Movement->ServicePriority.SourceStableKey &&
		Planned->ServicePriority.Band != EVoxelTerrainServiceBand::None &&
		Planned->ServicePriority.Band < Movement->ServicePriority.Band) return Planned;
	return Movement;
}

bool FVoxelCollisionPresenter::HasCollisionGroupDemand(const FIntVector& InAnchor,
	const TMap<FIntVector, FVoxelExactDemand>& InPlanned) const
{
	for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		const auto* Demand = FindCollisionDemand(VoxelCollisionGroup::Member(InAnchor, Index), InPlanned);
		if (!Demand || (!Demand->bCollision && !Demand->bWarmupCollision)) return false;
	}
	return true;
}

const FVoxelSection* FVoxelCollisionPresenter::FindSectionForCollision(const FIntVector& InSection,
	const bool bAllowMovementAllocation)
{
	auto* Runtime = Module.GetRuntime();
	if (!Runtime || Runtime->Epoch() != WorldEpoch) return nullptr;
	if (const auto* Existing = Runtime->FindSection(InSection))
		return Existing->Retirement.State == EVoxelRuntimeRetirementState::Detaching ? nullptr : Existing;
	if (!bAllowMovementAllocation || !Module.FindMovementCollisionDemand(InSection)) return nullptr;
	// 移动需求只取得有界、可退休的区段身份。几何照常来自当前的近景网格。
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionAllocateMovementSection);
	return Runtime->FindOrAllocate(InSection, GFrameCounter);
}

FVoxelCollisionPresenter::FBodyRecord* FVoxelCollisionPresenter::FindOrAddBody(
	const FVoxelGenerationConsumerKey& InConsumer)
{
	const auto Resources = Scheduler.GetTerrainResources();
	if (!Control)
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		if (!Resources->Acquire(InConsumer, EVoxelTerrainResourcePool::Resident,
			VoxelBoundedAllocation::WorkerSharedBytes<FControlState>(), Lease)) return nullptr;
		Control = VoxelBoundedAllocation::MakeWorkerShared<FControlState>(MoveTemp(Lease));
	}
	bool bAdded = false;
	auto* Body = Control->Index.FindOrAdd(InConsumer.Min, *Resources, InConsumer, bAdded);
	if (bAdded)
	{
		check(NextBodyQueueSerial < MAX_uint64);
		Body->QueueSerial = ++NextBodyQueueSerial;
		Body->QueuedAt = FPlatformTime::Seconds();
	}
	return Body;
}

void FVoxelCollisionPresenter::RemoveBody(FBodyRecord& InBody)
{
	check(Control);
	Control->Deactivate(InBody);
	Control->Index.Remove(InBody);
}

bool FVoxelCollisionPresenter::IsDemanded(const FIntVector& InSection) const
{
	const auto* Demand = FindCollisionDemand(InSection, Module.GetCurrentInterest().Exact);
	// 实际 Nav 查询/路径尚未归还时，Source 和 Simulation 退出也不撤销其物理输入。
	return (Demand && (Demand->bCollision || Demand->bWarmupCollision)) ||
		Module.IsSimulationResident(InSection) || Module.IsNavigationResident(InSection);
}

bool FVoxelCollisionPresenter::EnsureNavigationDemand(const FIntVector& InSection)
{
	check(IsInGameThread());
	const auto* Data = Module.GetRuntime() ? Module.GetRuntime()->FindSection(InSection) : nullptr;
	if (!Data) return false;
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Data->Incarnation, InSection, ++NextLeaseSerial);
	auto* Body = FindOrAddBody(Consumer);
	if (!Body) return false;
	if (Body->RequestedStamp.OwnerIncarnation == 0) Body->RequestedStamp = CaptureInputStamp(InSection);
	if (!IsReady(InSection))
	{
		if (Body->GroupAnchor) Body = FindBody(Body->GroupAnchor.GetValue());
		check(Body);
		Control->Activate(*Body);
	}
	return true;
}

bool FVoxelPhysicsReceipt::MatchesInput(const FVoxelTaskStamp& InInput, const FGuid& InSceneEpoch) const
{
	return WorldEpoch != 0 && PresenterOwnerId.IsValid() && SceneEpoch.IsValid() && SectionIncarnation != 0 &&
		WorldEpoch == InInput.WorldEpoch && PresenterOwnerId == InInput.OwnerId &&
		SceneEpoch == InSceneEpoch && PhysicsStep != INDEX_NONE && BodyGeneration != 0 &&
		Section == InInput.Section && SectionToken == InInput.Token && SectionIncarnation == InInput.OwnerIncarnation &&
		DataRevision == InInput.Revision && ContentRevision == InInput.GeometryRevision &&
		RegistryRevision == InInput.RegistryRevision && ShapeRevision == InInput.ShapeRevision &&
		NeighborRevision == InInput.NeighborRevision;
}

FVoxelTaskStamp FVoxelCollisionPresenter::CaptureInputStamp(const FIntVector& InSection) const
{
	const auto* Data = Module.GetRuntime()->FindSection(InSection);
	check(Data);
	FVoxelTaskStamp Stamp;
	Stamp.OwnerId = OwnerId;
	Stamp.OwnerIncarnation = Data->Incarnation;
	Stamp.WorldEpoch = WorldEpoch;
	Stamp.Token = Data->Stamp.Token;
	Stamp.Revision = Data->CommittedRevision;
	Stamp.Section = InSection;
	Stamp.GeometryRevision = Module.GetRuntime()->GetChangeHierarchy().GetSectionRevision(InSection);
	Stamp.NeighborRevision = Module.GetRuntime()->GetChangeHierarchy().GetNeighborSectionRevision(InSection);
	Stamp.RegistryRevision = Module.GetRegistry()->Hash;
	Stamp.ShapeRevision = Module.GetShapes()->GetContentHash();
	return Stamp;
}

TSharedPtr<FVoxelCollisionPresenter::FPhysicsSync, ESPMode::ThreadSafe>
FVoxelCollisionPresenter::PreparePhysicsSync(const FIntVector& InSection)
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	const uint64 Bytes = VoxelBoundedAllocation::SharedBytes<FPhysicsSync>() +
		FMemory::QuantizeSize(sizeof(Chaos::FSimCallbackCommandObject), alignof(Chaos::FSimCallbackCommandObject)) +
		VoxelBoundedAllocation::FunctionBytes<FPhysicsSyncCommand>();
	const auto* Body = FindBody(InSection);
	check(Body);
	const uint64 Incarnation = Body->RequestedStamp.OwnerIncarnation;
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Incarnation, InSection, ++NextLeaseSerial);
	if (!Scheduler.GetTerrainResources()->Acquire(Consumer, EVoxelTerrainResourcePool::Input, Bytes, Lease)) return nullptr;
	auto Sync = MakeShared<FPhysicsSync, ESPMode::ThreadSafe>();
	Sync->MetadataLease = MoveTemp(Lease);
	return Sync;
}

void FVoxelCollisionPresenter::Tick(const TMap<FIntVector, FVoxelExactDemand>& InDemand, const uint64 InInterestRevision)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionServiceTick);
#if !UE_BUILD_SHIPPING
	FControlState::FServiceWindow TickWindow;
	TickWindow.Ticks = 1;
	TickWindow.ExitOther = 1;
	ON_SCOPE_EXIT
	{
		if (Control) Control->ServiceWindow.Accumulate(TickWindow);
	};
#endif
	const auto Snapshot = Module.GetCurrentInterestSnapshot();
	if (!Snapshot || !Snapshot->PublicationInputs) return;
	const auto& Keys = Snapshot->PublicationInputs->RuntimeSections;
	const bool bFixedGroups = Module.GetViewSettings().Fine.MaximumPageLevel == 1;
	const bool bCanUseEarlyFineGeometry = UsesClientFineGeometry(Module);
	if (bCanUseEarlyFineGeometry && (!StandaloneDemandRevision.IsSet() || StandaloneDemandRevision.GetValue() != InInterestRevision))
	{
		StandaloneDemandRevision = InInterestRevision;
		StandaloneDiscoveryRemaining = Keys.Num();
	}
	const double Deadline = Module.GetTerrainFrameContext().Deadline(bFixedGroups ? 1.0 : 0.5);
#if !UE_BUILD_SHIPPING
	if (FPlatformTime::Seconds() >= NextActiveDiagnostic)
	{
		UE_LOG(LogTemp, Display, TEXT("Voxel collision work: records=%d active=%d emptyBuilds=%llu nonemptyBuilds=%llu sharedMeshBuilds=%llu emptyReceipts=%llu nonemptyReceipts=%llu exactAirGroups=%llu sharedMeshGroups=%llu snapshotGroups=%llu"),
			Control ? Control->Index.Num() : 0, Control ? Control->ActiveCount : 0,
			EmptyBuilds, NonemptyBuilds, SharedMeshBuilds, EmptyReceipts, NonemptyReceipts,
			Control ? Control->ExactAirGroupsPrepared : uint64(0),
			Control ? Control->SharedMeshGroupsPrepared : uint64(0),
			Control ? Control->SnapshotGroupsSubmitted : uint64(0));
		if (Control)
		{
			const auto& Window = Control->ServiceWindow;
			if (const FBodyRecord* Body = Control->ActiveHead; Body && Window.AdvanceCalls && !Window.WaitingCook && !Window.WaitingPhysics)
			{
				UE_LOG(LogTemp, Display, TEXT("Voxel active collision sample: section=%s grouped=%d invalidated=%d installed=%d prepared=%d preparingComponent=%d installedComponent=%d retiring=%d sync=%d currentStamp=%d task=%d failed=%d capacityBlocked=%d nativeCapacityBlocked=%d"),
					*Body->Section.ToString(), Body->GroupAnchor.IsSet(), Body->bGroupInvalidated, Body->bInstalled,
					Body->Prepared.IsValid(), Body->PreparingComponent.IsValid(), Body->Component.IsValid(), Body->bRetiring,
					Body->Sync.IsValid(), Module.GetRuntime()->FindSection(Body->Section) && Body->PreparedStamp == CaptureInputStamp(Body->Section),
					Scheduler.Has(Body->PreparedStamp, EVoxelTaskKind::BuildCollision), Body->bHasFailure, Body->bCapacityBlocked,
					Body->PreparingComponent.IsValid() && Body->PreparingComponent->IsNativeRetirementCapacityBlocked());
			}
			UE_LOG(LogTemp, Display, TEXT("Voxel collision service window: preControlTicksExcluded=1 ticks=%llu criticalScans=%llu criticalCandidates=%llu demandScans=%llu demandCandidates=%llu activeScans=%llu activeCandidates=%llu indexScans=%llu indexCandidates=%llu waitingCook=%llu waitingPhysics=%llu waitingFineGeometry=%llu advanceCalls=%llu emptySyncBatchedOnRequest=%llu ticksPast16=%llu extraAdvanceCalls=%llu exitBeforeCollection=%llu exitAfterCollection=%llu exitSelectNoRunnable=%llu exitStepLimit=%llu exitOther=%llu"),
				Window.Ticks, Window.Scans[0], Window.Candidates[0], Window.Scans[1], Window.Candidates[1],
				Window.Scans[2], Window.Candidates[2], Window.Scans[3], Window.Candidates[3], Window.WaitingCook,
				Window.WaitingPhysics, Window.WaitingFineGeometry, Window.AdvanceCalls, Window.EmptySyncBatchedOnRequest,
				Window.TicksPast16, Window.ExtraAdvanceCalls,
				Window.ExitBeforeCollection, Window.ExitAfterCollection, Window.ExitNoCandidate, Window.ExitStepLimit, Window.ExitOther);
			Control->ServiceWindow = {};
		}
		NextActiveDiagnostic = FPlatformTime::Seconds() + 5.0;
	}
#endif
	struct FOperation { FIntVector Section; bool bBody = false; };
	if (FPlatformTime::Seconds() >= Deadline)
	{
#if !UE_BUILD_SHIPPING
		TickWindow.ExitOther = 0;
		TickWindow.ExitBeforeCollection = 1;
#endif
		return;
	}
	TSharedPtr<FPhysicsSync, ESPMode::ThreadSafe> EmptySync;
	ON_SCOPE_EXIT
	{
		if (!EmptySync) return;
		FPhysScene* Scene = Module.GetWorld() ? Module.GetWorld()->GetPhysicsScene() : nullptr;
		if (Scene && Scene->GetSolver()) Scene->GetSolver()->EnqueueCommandImmediate(FPhysicsSyncCommand{EmptySync, Scene->GetSolver()});
		else EmptySync->bComplete.Store(true);
	};
	TArray<FVoxelTerrainServiceCandidate, TInlineAllocator<128>> Candidates;
	TArray<FOperation, TInlineAllocator<128>> Operations;
	TSet<FIntVector, DefaultKeyFuncs<FIntVector>, TInlineSetAllocator<128>> CapturedSections;
	const double QueuedAt = FPlatformTime::Seconds();
	// 轮询候选与实际推进共享同一时间片，给已找到的工作留出执行时间。
	const double CollectionDeadline = bFixedGroups ? FMath::Lerp(QueuedAt, Deadline, 0.5) : Deadline;
	const double ReceiptDeadline = FMath::Min(CollectionDeadline, QueuedAt + 0.0002);
	int32 EmptyReceiptsRemaining = 16;
	const auto CompleteEmptyReceipt = [&](FBodyRecord& Body)
	{
		if (EmptyReceiptsRemaining == 0 || FPlatformTime::Seconds() >= ReceiptDeadline ||
			!Body.Sync || !Body.Sync->bComplete.Load() || !Body.SyncPrepared || !Body.bInstalledEmpty ||
			(Body.GroupAnchor && Body.GroupAnchor.GetValue() != Body.Section) ||
			Body.bRetiring || Body.Component || Body.RetiringComponent || Body.Prepared) return false;
		// 空结果只剩回执发布，保留逐区块的版本复核，无需再与物理体构建争用候选择优。
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionCompleteEmptyReceipt);
		--EmptyReceiptsRemaining;
		AdvanceBody(Body.Section, Body, EmptySync);
		if (IsReady(Body.Section) && Body.OcclusionRefreshMask == 0) Control->Deactivate(Body);
		return true;
	};
	const auto BatchPreparedEmpty = [&](const FIntVector& Key)
	{
		auto* Body = FindBody(Key);
		if (!Body || !Body->Prepared || !Body->Prepared->IsEmpty() || Body->PreparingComponent || Body->Component ||
			Body->Sync || Body->bRetiring || FPlatformTime::Seconds() + StepCostMicroseconds * 0.000001 >= Deadline) return;
		// 空结果加入本批物理确认，各区块仍保留独立回执。
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionBatchNewEmpty);
		AdvanceBody(Key, *Body, EmptySync);
#if !UE_BUILD_SHIPPING
		if (const auto* Batched = FindBody(Key); Batched && Batched->Sync && Batched->Sync == EmptySync)
			++TickWindow.EmptySyncBatchedOnRequest;
#endif
	};
	double EmptySubmissionDeadline = 0.0;
	int32 EmptySubmissionsRemaining = 8;
	const auto NeighborsReadyForBackground = [&](const FIntVector& Key, const FVoxelExactDemand& Demand)
	{
		if (Demand.bMovementCriticalCollision || Demand.bWarmupCollision || Demand.bSimulation) return true;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (const int32 Direction : {-1, 1})
			{
				const int64 Coordinate = int64(Key[Axis]) + Direction;
				if (Coordinate < MIN_int32 || Coordinate > MAX_int32) continue;
				FIntVector Neighbor = Key;
				Neighbor[Axis] = int32(Coordinate);
				const auto* NeighborDemand = InDemand.Find(Neighbor);
				if (!NeighborDemand || !NeighborDemand->bData) continue;
				const auto* NeighborData = Module.GetRuntime()->FindSection(Neighbor);
				if (!NeighborData || NeighborData->Status != EVoxelSectionStatus::DataReady) return false;
			}
		}
		return true;
	};
	const auto* View = Module.GetViewManager();
	const auto CanRequestCollision = [&](const FIntVector& Key, const FVoxelExactDemand* Demand, bool* OutKnownEmpty = nullptr)
	{
		const FIntVector Anchor = VoxelCollisionGroup::Anchor(Key);
		const bool bGroup = bFixedGroups && HasCollisionGroupDemand(Anchor, InDemand);
		if (bGroup && Key != Anchor) return false;
		const auto& Runtime = *Module.GetRuntime();
		if (!bCanUseEarlyFineGeometry && !(bGroup ? HasCollisionGroupSections(Runtime, Anchor, false) :
			IsCollisionSectionCurrent(Runtime.FindSection(Key), false))) return false;
		bool bFineGeometryExpected = false;
		const auto Geometry = View ? View->FindFineCollisionGeometry(Key, bFineGeometryExpected) : nullptr;
		if (bCanUseEarlyFineGeometry)
		{
#if !UE_BUILD_SHIPPING
			if (!Geometry) ++TickWindow.WaitingFineGeometry;
#endif
			if (!Geometry || (bGroup && !HasCollisionGroupSections(Runtime, Anchor, true))) return false;
			FVoxelSectionCollisionResult Probe;
			if (!Probe.BindFineGeometry(Geometry, Key, bGroup ? VoxelCollisionGroup::SideCells : VoxelBlock::Size)) return false;
			if (OutKnownEmpty) *OutKnownEmpty = Probe.IsEmpty();
			return true;
		}
		if (bFineGeometryExpected && !Geometry && !(bGroup && Demand && RequiresImmediateCollision(*Demand)))
		{
#if !UE_BUILD_SHIPPING
			++TickWindow.WaitingFineGeometry;
#endif
			return false;
		}
		if (OutKnownEmpty && Geometry && Geometry->bKnownEmpty)
		{
			*OutKnownEmpty = !Geometry->Pieces.ContainsByPredicate(
				[](const FVoxelFineMeshPiece& Piece) { return !Piece.bCollisionMeshCompatible; });
		}
		if (!Demand || NeighborsReadyForBackground(Key, *Demand)) return true;
		FVoxelSectionCollisionResult Probe;
		return Geometry && Probe.BindFineGeometry(Geometry, Key);
	};
	const auto AddDemandCandidate = [&](const FIntVector& Key, const bool bMovement = false)
	{
		if (CapturedSections.Contains(Key)) return;
		const auto* Demand = FindCollisionDemand(Key, InDemand);
		if (!Demand || (!Demand->bCollision && !Demand->bWarmupCollision)) return;
		const auto* Data = FindSectionForCollision(Key, bMovement);
		FBodyRecord* Body = FindBody(Key);
		if (!bMovement && bCanUseEarlyFineGeometry && !Body && StandaloneDiscoveryRemaining == 0) return;
		if (!IsCollisionSectionCurrent(Data, bCanUseEarlyFineGeometry) ||
			(Body && Body->GroupAnchor) ||
			(IsReady(Key, Data, Body) && (!Body || Body->OcclusionRefreshMask == 0))) return;
		if (Body && (Body->Prepared || Body->Sync))
		{
			if (CompleteEmptyReceipt(*Body)) return;
			if ((Body->Sync && !Body->Sync->bComplete.Load()) ||
				(Body->PreparingComponent && Body->PreparingComponent->IsDetachedCookRunning())) return;
			CapturedSections.Add(Key);
			auto& Candidate = Candidates.AddDefaulted_GetRef();
			Candidate.Index = Operations.Add({Key, true});
			Candidate.Priority = Module.GetSectionUpdatePriority(Key, Demand->ServicePriority);
			Candidate.FirstQueuedSeconds = Body->QueuedAt;
			Candidate.Sequence = Body->QueueSerial;
			Candidate.EstimatedMicroseconds = StepCostMicroseconds;
			Candidate.bRunnable = true;
			return;
		}
		const auto Stamp = CaptureInputStamp(Key);
		if (Scheduler.Has(Stamp, EVoxelTaskKind::BuildCollision) ||
			(Body && Body->bHasFailure && Body->FailedStamp == Stamp)) return;
		if (!CanRequestCollision(Key, Demand)) return;
		CapturedSections.Add(Key);
		auto& Candidate = Candidates.AddDefaulted_GetRef();
		Candidate.Index = Operations.Add({Key, false});
		Candidate.Priority = Module.GetSectionUpdatePriority(Key, Demand->ServicePriority);
		Candidate.FirstQueuedSeconds = Body && Body->RequestedStamp == Stamp ? Body->QueuedAt : QueuedAt;
		Candidate.Sequence = Data->Stamp.Token;
		Candidate.EstimatedMicroseconds = StepCostMicroseconds;
		Candidate.bRunnable = true;
	};
	const auto AddBodyCandidate = [&](FBodyRecord* Body)
	{
		if (!Body || CapturedSections.Contains(Body->Section)) return;
		if (Body->GroupAnchor && Body->GroupAnchor.GetValue() != Body->Section) return;
		if (CompleteEmptyReceipt(*Body)) return;
		if (Body->Sync && !Body->Sync->bComplete.Load())
		{
#if !UE_BUILD_SHIPPING
			if (Body->bActive) ++TickWindow.WaitingPhysics;
#endif
			return;
		}
		if (Body->PreparingComponent && Body->PreparingComponent->IsDetachedCookRunning())
		{
#if !UE_BUILD_SHIPPING
			if (Body->bActive) ++TickWindow.WaitingCook;
#endif
			return;
		}
		const FIntVector Key = Body->Section;
		const auto* Demand = FindCollisionDemand(Key, InDemand);
		if (bCanUseEarlyFineGeometry && EmptySubmissionsRemaining > 0 && Demand &&
			Demand->ServicePriority.Band > EVoxelTerrainServiceBand::P1 && Body->Prepared && Body->Prepared->IsEmpty() &&
			!Body->bInstalled && !Body->Component && !Body->Sync && FPlatformTime::Seconds() < EmptySubmissionDeadline)
		{
			BatchPreparedEmpty(Key);
			if (Body->Sync)
			{
				--EmptySubmissionsRemaining;
				CapturedSections.Add(Key);
				return;
			}
		}
		if (Body->GroupAnchor && !Body->Prepared && !Body->Sync && !Body->bGroupInvalidated &&
			Scheduler.Has(Body->PreparedStamp, EVoxelTaskKind::BuildCollision)) return;
		if (Body->GroupAnchor && !Body->Prepared && !Body->Sync && IsReady(Key) && IsGroupCurrent(*Body))
		{
			Control->Deactivate(*Body);
			return;
		}
		const bool bGenerate = !Body->GroupAnchor && !Body->Prepared && !Body->Sync && !Body->bRetiring && IsDemanded(Key);
		if (bGenerate)
		{
			const auto* Data = Module.GetRuntime()->FindSection(Key);
			if (!IsCollisionSectionCurrent(Data, bCanUseEarlyFineGeometry)) return;
			if (IsReady(Key, Data, Body) && Body->OcclusionRefreshMask == 0)
			{
				Control->Deactivate(*Body);
				return;
			}
			const auto Stamp = CaptureInputStamp(Key);
			if (Body->bHasFailure && Body->FailedStamp == Stamp)
			{
				Control->Deactivate(*Body);
				return;
			}
			if (Scheduler.Has(Stamp, EVoxelTaskKind::BuildCollision)) return;
			const bool bCanBatchEmpty = Body->bActive && EmptySubmissionsRemaining > 0 && Demand && Demand->bCollision &&
				Demand->ServicePriority.Band > EVoxelTerrainServiceBand::P1 &&
				!Body->bInstalled && !Body->Component && FPlatformTime::Seconds() < EmptySubmissionDeadline;
			bool bKnownEmpty = false;
			if (!CanRequestCollision(Key, Demand, bCanBatchEmpty ? &bKnownEmpty : nullptr)) return;
			if (bKnownEmpty && FPlatformTime::Seconds() < EmptySubmissionDeadline)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionSubmitKnownEmpty);
				--EmptySubmissionsRemaining;
				CapturedSections.Add(Key);
				RequestCollision(Key, Data->CommittedRevision, *Demand);
				BatchPreparedEmpty(Key);
				return;
			}
		}
		CapturedSections.Add(Key);
		auto& Candidate = Candidates.AddDefaulted_GetRef();
		Candidate.Index = Operations.Add({Key, !bGenerate});
		if (Demand) Candidate.Priority = Module.GetSectionUpdatePriority(Key, Demand->ServicePriority);
		else if (bGenerate) Candidate.Priority = {EVoxelTerrainServiceBand::P2, 0.0, 0.0, 0, OwnerId};
		else Candidate.Priority = {EVoxelTerrainServiceBand::P6, 0.0, 0.0, MAX_int32, OwnerId};
		Candidate.FirstQueuedSeconds = Body->QueuedAt;
		Candidate.Sequence = Body->QueueSerial;
		Candidate.EstimatedMicroseconds = StepCostMicroseconds;
		Candidate.bRunnable = true;
	};
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionCollectCandidates);
		Module.VisitRecentSectionEdits([&](const FIntVector& Key)
		{
			if (FPlatformTime::Seconds() >= CollectionDeadline) return false;
			if (auto* Body = FindBody(Key); Body && Body->GroupAnchor)
			{
				AddBodyCandidate(FindBody(Body->GroupAnchor.GetValue()));
			}
			else
			{
				AddDemandCandidate(Key);
			}
			return true;
		});
		Module.VisitMovementSections([&](const FIntVector& Key)
		{
			if (FPlatformTime::Seconds() >= CollectionDeadline) return;
			if (auto* Body = FindBody(Key); Body && Body->GroupAnchor && Module.FindMovementCollisionDemand(Key))
			{
				// 单人 8 米碰撞组由本区段持有。烹饪、安装和物理确认均沿同一走廊优先推进。
				if (Body->GroupAnchor.GetValue() == Key && (Body->bActive || (!Body->bHasFailure && !IsReady(Key))))
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionServiceMovementOwner);
					AddBodyCandidate(Body);
				}
				return;
			}
			AddDemandCandidate(Key, true);
		});
		// 全窗口碰撞可能包含数万个 Section；关键移动需求须独立轮询，不能等待全表扫描。
		const TArray<int32>& Critical = Snapshot->ExactAdmissionLanes[0];
#if !UE_BUILD_SHIPPING
		int32 PreviousCandidates = Candidates.Num();
#endif
		for (int32 Scan = 0; Scan < FMath::Min(32, Critical.Num()); ++Scan)
		{
#if !UE_BUILD_SHIPPING
			++TickWindow.Scans[0];
#endif
			CriticalDemandCursor %= Critical.Num();
			AddDemandCandidate(Snapshot->ExactOrder[Critical[CriticalDemandCursor++]]);
		}
#if !UE_BUILD_SHIPPING
		TickWindow.Candidates[0] = Candidates.Num() - PreviousCandidates;
		PreviousCandidates = Candidates.Num();
#endif
		const bool bCriticalCandidates = !Candidates.IsEmpty();
		const int32 DemandScanLimit = bFixedGroups && Control && Control->ActiveCount > 0 ? 8 : 32;
		const int32 DiscoveryCount = bCanUseEarlyFineGeometry ? FMath::Min(StandaloneDiscoveryRemaining, Keys.Num()) : Keys.Num();
		for (int32 Scan = 0; Scan < FMath::Min(DemandScanLimit, DiscoveryCount) &&
			(!bFixedGroups || FPlatformTime::Seconds() < CollectionDeadline); ++Scan)
		{
#if !UE_BUILD_SHIPPING
			++TickWindow.Scans[1];
#endif
			DemandCursor %= Keys.Num();
			AddDemandCandidate(Keys[DemandCursor++]);
			if (bCanUseEarlyFineGeometry) --StandaloneDiscoveryRemaining;
		}
#if !UE_BUILD_SHIPPING
		TickWindow.Candidates[1] = Candidates.Num() - PreviousCandidates;
		PreviousCandidates = Candidates.Num();
#endif
		// 已提交的碰撞工作直接参与同一个服务选择，避免被数万个已安装记录淹没。
		if (!bCriticalCandidates)
			EmptySubmissionDeadline = FMath::Min(CollectionDeadline, FPlatformTime::Seconds() + 0.00012);
		const int32 ActiveScans = Control ? FMath::Min(32, Control->ActiveCount) : 0;
		for (int32 Scan = 0; Control && Scan < ActiveScans && Control->ActiveCount > 0 &&
			(!bFixedGroups || FPlatformTime::Seconds() < CollectionDeadline); ++Scan)
		{
#if !UE_BUILD_SHIPPING
			++TickWindow.Scans[2];
#endif
			auto* Body = Control->NextActive();
			check(Body);
			AddBodyCandidate(Body);
		}
#if !UE_BUILD_SHIPPING
		TickWindow.Candidates[2] = Candidates.Num() - PreviousCandidates;
		PreviousCandidates = Candidates.Num();
#endif
		for (int32 Scan = 0; Control && Scan < FMath::Min(DemandScanLimit, Control->Index.Num()) &&
			(!bFixedGroups || FPlatformTime::Seconds() < CollectionDeadline); ++Scan)
		{
#if !UE_BUILD_SHIPPING
			++TickWindow.Scans[3];
#endif
			auto* Body = Control->Index.NextForScan();
			check(Body);
			if (!Body->bActive) AddBodyCandidate(Body);
		}
#if !UE_BUILD_SHIPPING
		TickWindow.Candidates[3] = Candidates.Num() - PreviousCandidates;
#endif
	}
	// 候选每帧采样一次；同一 Section 本帧只推进一步，避免每步重复扫描整个候选集。
	constexpr int32 MaxCollisionStepsPerTick = 32;
#if !UE_BUILD_SHIPPING
	constexpr int32 PreviousCollisionStepsPerTick = 16;
#endif
	int32 Work = 0;
	for (; Work < MaxCollisionStepsPerTick && FPlatformTime::Seconds() < Deadline; ++Work)
	{
		const double Now = FPlatformTime::Seconds();
		FVoxelTerrainServiceCapacity Capacity;
		Capacity.bAllowOverdueOpportunity = Module.GetTerrainFrameContext().IsOverdueOpportunityAvailable();
		FVoxelTerrainServiceCharge Charge;
		int32 Chosen;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionSelectCandidate);
			Chosen = Selection.Select(Candidates, Capacity, Now, Charge);
		}
		if (Chosen == INDEX_NONE)
		{
#if !UE_BUILD_SHIPPING
			if (!Candidates.ContainsByPredicate([](const FVoxelTerrainServiceCandidate& Candidate) { return Candidate.bRunnable; }))
			{
				TickWindow.ExitOther = 0;
				TickWindow.ExitNoCandidate = 1;
			}
#endif
			return;
		}
		if (FPlatformTime::Seconds() >= Deadline)
		{
			Selection.RefundBeforeStart(Charge.Serial);
#if !UE_BUILD_SHIPPING
			TickWindow.ExitOther = 0;
			TickWindow.ExitAfterCollection = 1;
#endif
			return;
		}
#if !UE_BUILD_SHIPPING
		if (Work == PreviousCollisionStepsPerTick) ++TickWindow.TicksPast16;
#endif
		if (Charge.bOverdueOpportunity) Module.GetTerrainFrameContext().ConsumeOverdueOpportunity();
		const double Start = FPlatformTime::Seconds();
		const auto Operation = Operations[Chosen];
		Candidates[Chosen].bRunnable = false;
		if (Operation.bBody)
		{
			if (auto* Body = FindBody(Operation.Section))
			{
#if !UE_BUILD_SHIPPING
				++TickWindow.AdvanceCalls;
				if (Work >= PreviousCollisionStepsPerTick) ++TickWindow.ExtraAdvanceCalls;
#endif
				AdvanceBody(Operation.Section, *Body, EmptySync);
			}
			if (auto* Body = FindBody(Operation.Section); Body && !Body->Prepared && !Body->Sync &&
				((IsReady(Operation.Section) && Body->OcclusionRefreshMask == 0) || Body->bHasFailure)) Control->Deactivate(*Body);
		}
		else if (const auto* Data = Module.GetRuntime()->FindSection(Operation.Section))
		{
#if !UE_BUILD_SHIPPING
			++TickWindow.AdvanceCalls;
			if (Work >= PreviousCollisionStepsPerTick) ++TickWindow.ExtraAdvanceCalls;
#endif
			const auto* Demand = FindCollisionDemand(Operation.Section, InDemand);
			FVoxelExactDemand NavigationDemand;
			NavigationDemand.bCollision = true;
			NavigationDemand.ServicePriority = {EVoxelTerrainServiceBand::P2, 0.0, 0.0, 0, OwnerId};
			RequestCollision(Operation.Section, Data->CommittedRevision,
				Demand && (Demand->bCollision || Demand->bWarmupCollision) ? *Demand : NavigationDemand);
			BatchPreparedEmpty(Operation.Section);
		}
		const double Cost = FMath::Max(1.0, (FPlatformTime::Seconds() - Start) * 1000000.0);
		verify(Selection.Settle(Charge.Serial, Cost));
		StepCostMicroseconds = FMath::Lerp(StepCostMicroseconds, Cost, 0.15);
	}
#if !UE_BUILD_SHIPPING
	TickWindow.ExitOther = 0;
	if (Work == MaxCollisionStepsPerTick) TickWindow.ExitStepLimit = 1;
	else TickWindow.ExitAfterCollection = 1;
#endif
}

bool FVoxelCollisionPresenter::OnTask(FVoxelTaskResult&& InResult)
{
	if (InResult.Kind != EVoxelTaskKind::BuildCollision) return false;
	const auto* Data = Module.GetRuntime()->FindSection(InResult.Stamp.Section);
	auto* Body = FindBody(InResult.Stamp.Section);
	if (!Body || Body->bRetiring || !IsDemanded(InResult.Stamp.Section) || InResult.bCanceled ||
		InResult.Stamp.WorldEpoch != WorldEpoch || InResult.Stamp.OwnerId != OwnerId || !Data ||
		InResult.Stamp != Body->RequestedStamp || InResult.Stamp != CaptureInputStamp(InResult.Stamp.Section) ||
		(Body->GroupAnchor && !IsGroupCurrent(*Body))) return true;
	if (!InResult.bSuccess || !InResult.Collision || InResult.Collision->Stamp != InResult.Stamp)
	{
		Body->FailedStamp = InResult.Stamp;
		Body->bHasFailure = true;
		if (!Body->Prepared && !Body->Sync) Control->Deactivate(*Body);
		return true;
	}
	if (Body->PreparingComponent && Body->PreparedStamp != InResult.Stamp)
	{
		Body->PreparingComponent->DestroyComponent();
		Body->PreparingComponent.Reset();
		Body->PreparingLease.Reset();
	}
#if !UE_BUILD_SHIPPING
	if (InResult.Collision->IsEmpty()) ++EmptyBuilds;
	else ++NonemptyBuilds;
#endif
	Body->Prepared = MoveTemp(InResult.Collision);
	Body->bHasFailure = false;
	Body->PreparedStamp = InResult.Stamp;
	Control->Activate(*Body);
	return true;
}

void FVoxelCollisionPresenter::AdvanceBody(const FIntVector& InSection, FBodyRecord& InBody,
	TSharedPtr<FPhysicsSync, ESPMode::ThreadSafe>& InOutEmptySync)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionAdvanceBody);
	const bool bGroup = InBody.GroupAnchor.IsSet();
	if (bGroup && InBody.GroupAnchor.GetValue() != InSection) return;
	if (InBody.Sync)
	{
		if (!InBody.Sync->bComplete.Load()) return;
		const auto* Data = Module.GetRuntime()->FindSection(InSection);
		const bool bCurrent = !InBody.bRetiring && IsDemanded(InSection) && InBody.Sync->bCommitted.Load() && InBody.SyncPrepared &&
			IsCollisionSectionCurrent(Data, InBody.SyncPrepared->FineGeometry.IsValid()) &&
			InBody.InstalledStamp == CaptureInputStamp(InSection) &&
			(!InBody.SyncPrepared->FineGeometry || Module.IsOverlayVersionCurrent(InBody.SyncPrepared->FineGeometry->OverlayVersion)) &&
			(!bGroup || IsGroupCurrent(InBody));
		if (bCurrent)
		{
			InBody.InstalledOverlayVersion = InBody.SyncPrepared->FineGeometry ? InBody.SyncPrepared->FineGeometry->OverlayVersion : nullptr;
			SetReceipt(InBody, InBody.Sync->Step.Load());
			if (InBody.SyncPrepared)
			{
				InBody.InstalledUnknownHaloMask = InBody.SyncPrepared->UnknownHaloMask;
				InBody.RequestedUnknownHaloMask = InBody.InstalledUnknownHaloMask;
				InBody.OcclusionRefreshMask &= InBody.InstalledUnknownHaloMask;
#if !UE_BUILD_SHIPPING
				if (InBody.bInstalledEmpty) ++EmptyReceipts;
				else ++NonemptyReceipts;
#endif
			}
			InBody.bInstalledFromFineGeometry = InBody.SyncPrepared->FineGeometry.IsValid();
			InBody.bInstalled = true;
			if (InBody.Component) InBody.Component->MarkPhysicsCommitted();
			if (InBody.SyncPrepared && InBody.SyncPrepared->WorkReceipt) InBody.SyncPrepared->WorkReceipt->Resolve(true);
		}
		else InBody.bInstalled = false;
		InstallEvidence(InSection, InBody, !bCurrent);
		if (bGroup)
		{
			ApplyGroupReceipts(InBody, bCurrent);
			if (InBody.bRetiring) ResetGroup(InBody);
			else if (!bCurrent) InBody.bGroupInvalidated = true;
		}
		InBody.Sync.Reset();
		if (InBody.RetiringComponent) InBody.RetiringComponent->ReleasePreparedInputs(InBody.RetiringLease);
		InBody.RetiringComponent.Reset();
		InBody.RetiringLease.Reset();
		InBody.SyncPrepared.Reset();
		if (InBody.bRetiring)
		{
			if (IsDemanded(InSection))
			{
				// 原生注销回执只结束旧物理体；期间重新出现的Nav需求仍属于该局部服务记录。
				InBody.bRetiring = false;
				InBody.bHasFailure = false;
				InBody.RequestedStamp = {};
				InBody.InstalledStamp = {};
				InBody.InstalledOverlayVersion.Reset();
				InBody.bInstalledFromFineGeometry = false;
				InBody.Receipt = {};
				InBody.QueuedAt = FPlatformTime::Seconds();
				check(NextBodyQueueSerial < MAX_uint64);
				InBody.QueueSerial = ++NextBodyQueueSerial;
			}
			else RemoveBody(InBody);
		}
		return;
	}
	if (bGroup && (!IsGroupCurrent(InBody) ||
			(InBody.Prepared && InBody.Prepared->FineGeometry &&
				!Module.IsOverlayVersionCurrent(InBody.Prepared->FineGeometry->OverlayVersion)) ||
		(InBody.InstalledOverlayVersion && !Module.IsOverlayVersionCurrent(InBody.InstalledOverlayVersion))))
	{
		BeginRetirement(InBody);
		return;
	}
	if (!IsDemanded(InSection)) { BeginRetirement(InBody); return; }
	if (!InBody.Prepared) return;
	const auto* Data = Module.GetRuntime()->FindSection(InSection);
	if (!IsCollisionSectionCurrent(Data, InBody.Prepared->FineGeometry.IsValid()) ||
		InBody.PreparedStamp != InBody.RequestedStamp ||
		InBody.PreparedStamp != CaptureInputStamp(InSection) ||
		(InBody.Prepared->FineGeometry && !Module.IsOverlayVersionCurrent(InBody.Prepared->FineGeometry->OverlayVersion)))
	{
		if (InBody.PreparingComponent) InBody.PreparingComponent->DestroyComponent();
		InBody.PreparingComponent.Reset(); InBody.Prepared.Reset(); InBody.PreparingLease.Reset();
		return;
	}
	const auto Resources = Scheduler.GetTerrainResources();
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Data->Incarnation, InSection, ++NextLeaseSerial);
	if (!InBody.EvidenceLease && !Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Resident,
		33 * EvidenceNodeBytes() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelCollisionCoverageSnapshot>(), InBody.EvidenceLease, 34)) return;
	if (bGroup && !ReserveGroupEvidence(InBody)) return;
	if (InBody.Prepared->IsEmpty() && !InBody.PreparingComponent)
	{
		FPhysScene* Scene = Module.GetWorld()->GetPhysicsScene();
		if (!Scene || !Scene->GetSolver()) return;
		const bool bShareEmptySync = !InBody.Component;
		auto NewSync = bShareEmptySync ? InOutEmptySync : nullptr;
		if (!NewSync) NewSync = PreparePhysicsSync(InSection);
		if (!NewSync) return;
		if (bShareEmptySync) InOutEmptySync = NewSync;
		else FPhysicsCommand::ExecuteWrite(Scene, [&]
		{
			InBody.Component->DestroyComponent();
		});
		InBody.RetiringComponent = MoveTemp(InBody.Component);
		InBody.RetiringLease = MoveTemp(InBody.InstalledLease);
		InBody.InstalledStamp = InBody.PreparedStamp;
		InBody.SyncPrepared = MoveTemp(InBody.Prepared);
		InBody.bInstalled = false;
		InBody.bInstalledEmpty = true;
		InBody.Sync = MoveTemp(NewSync);
		Module.NotifyCollisionChanged(InSection);
		const auto Sync = InBody.Sync;
		if (!bShareEmptySync) Scene->GetSolver()->EnqueueCommandImmediate(FPhysicsSyncCommand{Sync, Scene->GetSolver()});
		return;
	}
	if (!InBody.PreparingComponent)
	{
		// 覆盖焊接索引、Chaos 顶点、三角形和构建 BVH 的同时存活峰值。
		const uint64 PhysicalPeak = sizeof(UVoxelCollisionComponent) + sizeof(UBodySetup) + 65536 +
			UVoxelCollisionComponent::PreparedReclaimBytes() +
			uint64(InBody.Prepared->GetVertexCount()) * 128 + uint64(InBody.Prepared->GetIndexCount() / 3) * 256;
		if (!Resources->Acquire(Consumer, InBody.Component ? EVoxelTerrainResourcePool::ResidentOverlap :
			EVoxelTerrainResourcePool::Resident, PhysicalPeak, InBody.PreparingLease, 1)) return;
		AActor* Owner = Module.GetTypedOuter<AActor>();
		if (!Owner) return;
		auto* Component = NewObject<UVoxelCollisionComponent>(Owner);
		Component->SetTerrainCollision();
		InBody.PreparingComponent.Reset(Component);
		Component->SetWorldLocation(FVector(InSection * VoxelBlock::Size) * Module.BlockSize());
		Component->RegisterComponent();
		if (!Component->BeginPrepareTriangles(InBody.Prepared, Module.BlockSize(), InBody.PreparingLease)) return;
	}
	const auto* CurrentDemand = FindCollisionDemand(InSection, Module.GetCurrentInterest().Exact);
	const FVoxelTerrainServicePriority ServicePriority = CurrentDemand &&
		(CurrentDemand->bCollision || CurrentDemand->bWarmupCollision) ? Module.GetSectionUpdatePriority(InSection, CurrentDemand->ServicePriority) :
		FVoxelTerrainServicePriority{EVoxelTerrainServiceBand::P2, 0.0, 0.0, 0, OwnerId};
	const auto Retirement = Module.GetPhysicsRetirement();
	if (!InBody.PreparingComponent->BeginDetachedCook(Scheduler, Consumer, InBody.PreparingLease,
		ServicePriority, InBody.QueuedAt, Retirement) ||
		InBody.PreparingComponent->IsDetachedCookRunning()) return;
	if (InBody.PreparingComponent->HasDetachedCookFailed())
	{
		const bool bCanceled = InBody.PreparingComponent->IsDetachedCookCanceled();
		if (!bCanceled)
		{
			InBody.FailedStamp = InBody.PreparedStamp;
			InBody.bHasFailure = true;
		}
		InBody.PreparingComponent->DestroyComponent();
		InBody.PreparingComponent.Reset();
		InBody.PreparingLease.Reset();
		if (bCanceled)
		{
			InBody.bHasFailure = false;
			UE_LOG(LogTemp, Display, TEXT("Native collision cook canceled; retrying original prepared input: section=%s epoch=%llu token=%llu revision=%llu"),
				*InSection.ToString(), WorldEpoch, InBody.PreparedStamp.Token, InBody.PreparedStamp.Revision);
		}
		else
		{
			UE_LOG(LogTemp, Error, TEXT("Native collision cook failed: section=%s epoch=%llu token=%llu revision=%llu"),
				*InSection.ToString(), WorldEpoch, InBody.PreparedStamp.Token, InBody.PreparedStamp.Revision);
			if (bGroup && Module.GetViewSettings().Fine.MaximumPageLevel > 1)
				ResetGroup(InBody, InBody.Prepared->FineGeometry->GeometryIdentity);
			InBody.Prepared.Reset();
		}
		return;
	}
	FPhysScene* Scene = Module.GetWorld()->GetPhysicsScene();
	if (!Scene || !Scene->GetSolver()) return;
	if (!InBody.PreparingComponent->PrepareNativeRetirement(InBody.Prepared->WorkReceipt)) return;
	auto NewSync = PreparePhysicsSync(InSection);
	if (!NewSync) return;
	bool bInstalled = false;
	// 同一个 Chaos Scene 写锁内先验证新 Body，再撤销旧 Body；失败保留旧物理集合。
	FPhysicsCommand::ExecuteWrite(Scene, [&]
	{
		bInstalled = InBody.PreparingComponent->InstallPreparedPhysics();
		if (bInstalled && InBody.Component) InBody.Component->DestroyComponent();
	});
	if (!bInstalled)
	{
		// 场景或接线暂不可用时保留同一候选、票据、旧已安装 Body；下一轮原尝试续行。
		return;
	}
	InBody.RetiringComponent = MoveTemp(InBody.Component);
	InBody.RetiringLease = MoveTemp(InBody.InstalledLease);
	InBody.Component = MoveTemp(InBody.PreparingComponent);
	InBody.InstalledLease = MoveTemp(InBody.PreparingLease);
	InBody.InstalledStamp = InBody.PreparedStamp;
	InBody.SyncPrepared = MoveTemp(InBody.Prepared);
	InBody.bInstalled = false;
	InBody.bInstalledEmpty = bGroup && (InBody.SyncPrepared->FineNonemptyAtoms & 1u) == 0;
	InBody.Sync = MoveTemp(NewSync);
	Module.NotifyCollisionChanged(InSection);
	const auto Sync = InBody.Sync;
	// 同批推送先安装／移除粒子，随后的一次性命令才确认 PT 已消费该版本。
	Scene->GetSolver()->EnqueueCommandImmediate(FPhysicsSyncCommand{Sync, Scene->GetSolver(), InBody.Component->CaptureNativeTicket()});
}

void FVoxelCollisionPresenter::InstallEvidence(const FIntVector& InSection, FBodyRecord& InBody, const bool bInRetired)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionInstallEvidence);
	check(InBody.EvidenceLease);
	auto Lease = InBody.EvidenceLease->Split(VoxelBoundedAllocation::WorkerSharedBytes<FVoxelCollisionCoverageSnapshot>());
	check(Lease);
	auto Snapshot = VoxelBoundedAllocation::MakeWorkerShared<FVoxelCollisionCoverageSnapshot>(Lease);
	Snapshot->WorldEpoch = WorldEpoch;
	Snapshot->Serial = ++CoverageSerial;
	Snapshot->ResourceLease = MoveTemp(Lease);
	Snapshot->Root = ChangeEvidence(Coverage ? Coverage->Root : nullptr, InSection,
		bInRetired ? TOptional<FVoxelPhysicsReceipt>() : TOptional<FVoxelPhysicsReceipt>(InBody.Receipt), InBody.EvidenceLease);
	Coverage = MoveTemp(Snapshot);
	InBody.EvidenceLease.Reset();
	if (InBody.InstalledLease) InBody.InstalledLease->Transfer(EVoxelTerrainResourcePool::Resident);
	// Ready 只能由实际 PT 回执唤醒；Cook 任务完成和安装发行都还不能启动 Simulation。
	Module.NotifyCollisionChanged(InSection);
}

void FVoxelCollisionPresenter::BeginRetirement(FBodyRecord& InBody)
{
	if (InBody.bRetiring) return;
	InBody.bCapacityBlocked = false;
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId,
		InBody.RequestedStamp.OwnerIncarnation, InBody.Section, ++NextLeaseSerial);
	if (!InBody.EvidenceLease && !Scheduler.GetTerrainResources()->Acquire(Consumer, EVoxelTerrainResourcePool::Resident,
		33 * EvidenceNodeBytes() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelCollisionCoverageSnapshot>(), InBody.EvidenceLease, 34)) return;
	if (InBody.GroupAnchor && !ReserveGroupEvidence(InBody)) return;
	FPhysScene* Scene = Module.GetWorld()->GetPhysicsScene();
	if (!Scene || !Scene->GetSolver()) return;
	auto NewSync = PreparePhysicsSync(InBody.Section);
	if (!NewSync) return;
	FPhysicsCommand::ExecuteWrite(Scene, [&]
	{
		if (InBody.Component) InBody.Component->DestroyComponent();
		if (InBody.PreparingComponent) InBody.PreparingComponent->DestroyComponent();
	});
	InBody.bInstalled = false;
	InBody.bRetiring = true;
	InBody.RetiringComponent = MoveTemp(InBody.Component);
	InBody.RetiringLease = MoveTemp(InBody.InstalledLease);
	InBody.PreparingComponent.Reset(); InBody.PreparingLease.Reset(); InBody.Prepared.Reset();
	InBody.Sync = MoveTemp(NewSync);
	Control->Activate(InBody);
	Module.NotifyCollisionChanged(InBody.Section);
	const auto Sync = InBody.Sync;
	Scene->GetSolver()->EnqueueCommandImmediate(FPhysicsSyncCommand{Sync, Scene->GetSolver()});
}

bool FVoxelCollisionPresenter::TryPrepareGroup(const FIntVector& InSection,
	const TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe>& InGeometry,
	const FVoxelExactDemand& InDemand)
{
	const FIntVector Anchor = VoxelCollisionGroup::Anchor(InSection);
	const bool bFixedGroup = Module.GetViewSettings().Fine.MaximumPageLevel == 1;
	for (int32 Index = 0; bFixedGroup && Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		if (!IsDemanded(VoxelCollisionGroup::Member(Anchor, Index))) return false;
	}
	FVoxelSectionCollisionResult GroupInput;
	const bool bSharedMesh = InGeometry && InGeometry->Attempt.Input.Shard.SideCells >= VoxelCollisionGroup::SideCells &&
		GroupInput.BindFineGeometry(InGeometry, Anchor, VoxelCollisionGroup::SideCells);
	if (bFixedGroup && !HasCollisionGroupSections(*Module.GetRuntime(), Anchor, bSharedMesh))
		return HasCollisionGroupDemand(Anchor, Module.GetCurrentInterest().Exact);
	if (!bFixedGroup && (!Module.IsAuthority() || !bSharedMesh ||
		(GroupInput.FineNonemptyAtoms & (GroupInput.FineNonemptyAtoms - 1)) == 0)) return false;
	const auto* View = Module.GetViewManager();
	bool bAwaitingFineGeometry = false;
	if (!bSharedMesh && UsesClientFineGeometry(Module)) return bFixedGroup;
	if (bFixedGroup && Module.IsAuthority() && !InGeometry && View && !RequiresImmediateCollision(InDemand))
	{
		const auto AvailableGeometry = View->FindFineCollisionGeometry(Anchor, bAwaitingFineGeometry);
		bAwaitingFineGeometry = bAwaitingFineGeometry && !AvailableGeometry;
	}
	const bool bProveExactAir = bAwaitingFineGeometry;
	FVoxelTaskStamp Stamps[VoxelCollisionGroup::MemberCount];
	for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		const FIntVector Section = VoxelCollisionGroup::Member(Anchor, Index);
		const auto* Data = Module.GetRuntime()->FindSection(Section);
		if (!IsDemanded(Section)) return false;
		if (!IsCollisionSectionCurrent(Data, bSharedMesh)) return bFixedGroup;
		if (bProveExactAir)
		{
			if (!Data->HasMaterializedBase()) return false;
			for (int32 Cell = 0; Cell < VoxelBlock::Volume; ++Cell)
				if (!Data->GetMaterializedBlock(Cell).IsAir()) return false;
		}
		if (const auto* Existing = FindBody(Section))
		{
			if (Existing->GroupAnchor || Existing->Component || Existing->PreparingComponent || Existing->Sync ||
				Existing->Prepared || (InGeometry && Existing->RejectedGroupGeometry == InGeometry->GeometryIdentity)) return bFixedGroup;
		}
		bool bExpected = false;
		if (bSharedMesh && View->FindFineCollisionGeometry(Section, bExpected) != InGeometry) return bFixedGroup;
		Stamps[Index] = CaptureInputStamp(Section);
		if (Scheduler.Has(Stamps[Index], EVoxelTaskKind::BuildCollision)) return bFixedGroup;
	}
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Stamps[0].OwnerIncarnation, Anchor, ++NextLeaseSerial);
	FBodyRecord* Members[VoxelCollisionGroup::MemberCount];
	for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		const auto MemberConsumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Stamps[Index].OwnerIncarnation,
			Stamps[Index].Section, ++NextLeaseSerial);
		Members[Index] = FindOrAddBody(MemberConsumer);
		if (!Members[Index]) return bFixedGroup;
	}
	const auto Resources = Scheduler.GetTerrainResources();
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	TSharedPtr<FVoxelSectionCollisionResult, ESPMode::ThreadSafe> Shared;
	uint8 UnknownHalos[VoxelCollisionGroup::MemberCount] = {};
	if (bSharedMesh || bProveExactAir)
	{
		// 全组当前版本的最终方块均为空气。跨格模型的碰撞仍由原始所属格构建。
		GroupInput.FineSideCells = VoxelCollisionGroup::SideCells;
		if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Staged,
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionCollisionResult>(), Lease)) return bFixedGroup;
		Shared = VoxelBoundedAllocation::MakeWorkerShared<FVoxelSectionCollisionResult>(Lease, MoveTemp(GroupInput));
		Shared->ResourceLease = MoveTemp(Lease);
		Shared->Stamp = Stamps[0];
	}
	else
	{
		using FGroupSnapshots = TArray<FVoxelSectionSnapshot, TInlineAllocator<VoxelCollisionGroup::MemberCount>>;
		const uint64 InputBytes = VoxelBoundedAllocation::WorkerSharedBytes<FGroupSnapshots>() +
			VoxelCollisionGroup::MemberCount * (VoxelBoundedAllocation::ArrayBytes<uint32>(VoxelBlock::Volume) +
				6 * VoxelBoundedAllocation::ArrayBytes<uint32>(VoxelBlock::FaceArea));
		const uint64 OutputBytes = FVoxelCollisionBuilder::MaximumOutputBytes();
		const auto& Priority = InDemand.ServicePriority;
		FVoxelTaskRequest Request;
		Request.Kind = EVoxelTaskKind::BuildCollision;
		Request.Stamp = Stamps[0];
		Request.ServiceBand = Priority.Band;
		Request.SourceStableKey = Priority.SourceStableKey;
		Request.SourcePriority = Priority.SourcePriority;
		Request.DistanceScore = Priority.DistanceCells;
		Request.ForwardScore = Priority.ForwardScore;
		Request.WorkClass = FVoxelTerrainWorkSelection::IsNear(Priority.Band) ?
			EVoxelWorkClass::Critical : EVoxelWorkClass::Interactive;
		Request.FirstRunnableSeconds = FPlatformTime::Seconds();
		Request.InputBytes = InputBytes;
		Request.SetRequiredBindingInput(InputBytes, 2);
		Request.ReservedBytes = OutputBytes;
		if (!Scheduler.HasCompletionCapacity(FVoxelTaskScheduler::ResolveServicePriority(Request).Band) ||
			!Scheduler.CanEnqueue(Request)) return true;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InputLease;
		if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input, InputBytes, InputLease) ||
			Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Staged, OutputBytes, Lease, 0, InputBytes, 1) !=
				EVoxelTerrainResourceAdmission::Granted) return true;
		auto Snapshots = VoxelBoundedAllocation::MakeWorkerShared<FGroupSnapshots>(InputLease);
		Snapshots->SetNum(VoxelCollisionGroup::MemberCount);
		for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
		{
			if (!Module.GetRuntime()->CaptureSnapshot(Stamps[Index].Section, (*Snapshots)[Index], InputLease)) return true;
			for (int32 Face = 0; Face < 6; ++Face)
				if (!(*Snapshots)[Index].Known[Face]) UnknownHalos[Index] |= uint8(1u << Face);
		}
		auto Execute = [Snapshots, InputLease, Lease, Stamp = Stamps[0], Registry = Module.GetRegistry(),
			Shapes = Module.GetShapes(), BlockSizeCm = Module.BlockSize()](const TAtomic<bool>& InCancel)
		{
			FVoxelTaskResult Result;
			Result.Collision = VoxelBoundedAllocation::MakeWorkerShared<FVoxelSectionCollisionResult>(Lease);
			Result.Collision->ResourceLease = Lease;
			Result.Collision->Stamp = Stamp;
			Result.bSuccess = Registry && Shapes && FVoxelCollisionBuilder::BuildGroup(
				*Snapshots, *Registry, *Shapes, *Result.Collision, InCancel, BlockSizeCm);
			verify(Lease->Resize(Result.Collision->Bytes()));
			return Result;
		};
		FString Error;
		if (!Request.BindExecute(Resources, Scheduler.GetControlConsumer(), MoveTemp(Execute), Error) ||
			!Scheduler.Enqueue(MoveTemp(Request))) return true;
	}
	for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		auto& Member = *Members[Index];
		Member.GroupAnchor = Anchor;
		Member.RequestedStamp = Stamps[Index];
		Member.PreparedStamp = Stamps[Index];
		Member.bHasFailure = false;
		Member.bCapacityBlocked = false;
		Member.AdmissionConsumer = {};
		Member.RequestedUnknownHaloMask = UnknownHalos[Index];
		Control->Deactivate(Member);
	}
	auto& Owner = *Members[0];
	Owner.Prepared = MoveTemp(Shared);
	Control->Activate(Owner);
#if !UE_BUILD_SHIPPING
	if (bProveExactAir) ++Control->ExactAirGroupsPrepared;
	else if (bSharedMesh) ++Control->SharedMeshGroupsPrepared;
	else ++Control->SnapshotGroupsSubmitted;
#endif
	return true;
}

bool FVoxelCollisionPresenter::IsGroupCurrent(const FBodyRecord& InOwner) const
{
	if (InOwner.bGroupInvalidated) return false;
	const bool bFromFineGeometry = InOwner.Prepared ? InOwner.Prepared->FineGeometry.IsValid() :
		InOwner.SyncPrepared ? InOwner.SyncPrepared->FineGeometry.IsValid() : InOwner.bInstalledFromFineGeometry;
	for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		const FIntVector Section = VoxelCollisionGroup::Member(InOwner.Section, Index);
		const auto* Data = Module.GetRuntime()->FindSection(Section);
		const auto* Member = FindBody(Section);
		if (!IsCollisionSectionCurrent(Data, bFromFineGeometry) || !IsDemanded(Section) || !Member ||
			Member->PreparedStamp != CaptureInputStamp(Section)) return false;
	}
	return true;
}

bool FVoxelCollisionPresenter::ReserveGroupEvidence(const FBodyRecord& InOwner)
{
	const auto Resources = Scheduler.GetTerrainResources();
	for (int32 Index = 1; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		auto* Member = FindBody(VoxelCollisionGroup::Member(InOwner.Section, Index));
		check(Member);
		const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId,
			Member->PreparedStamp.OwnerIncarnation, Member->Section, ++NextLeaseSerial);
		if (!Member->EvidenceLease && !Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Resident,
			33 * EvidenceNodeBytes() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelCollisionCoverageSnapshot>(),
			Member->EvidenceLease, 34)) return false;
	}
	return true;
}

void FVoxelCollisionPresenter::SetReceipt(FBodyRecord& InBody, const int32 InPhysicsStep)
{
	const auto& Stamp = InBody.InstalledStamp;
	InBody.Receipt = {WorldEpoch, SceneEpoch, InPhysicsStep, InBody.Section, Stamp.Token, Stamp.Revision,
		Stamp.GeometryRevision, Stamp.RegistryRevision, Stamp.ShapeRevision, ++NextBodyGeneration, Stamp.OwnerIncarnation, OwnerId};
	InBody.Receipt.NeighborRevision = Stamp.NeighborRevision;
}

void FVoxelCollisionPresenter::ApplyGroupReceipts(FBodyRecord& InOwner, const bool bInCurrent)
{
	const uint8 Nonempty = bInCurrent ? InOwner.SyncPrepared->FineNonemptyAtoms : 0;
	for (int32 Index = 1; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		auto* Member = FindBody(VoxelCollisionGroup::Member(InOwner.Section, Index));
		check(Member);
		Member->bInstalled = bInCurrent;
		if (bInCurrent)
		{
			Member->InstalledStamp = Member->PreparedStamp;
			Member->bInstalledFromFineGeometry = InOwner.bInstalledFromFineGeometry;
			Member->InstalledOverlayVersion = InOwner.InstalledOverlayVersion;
			Member->bInstalledEmpty = (Nonempty & (1u << Index)) == 0;
			Member->InstalledUnknownHaloMask = InOwner.SyncPrepared->GroupUnknownHaloMasks[Index];
			Member->RequestedUnknownHaloMask = Member->InstalledUnknownHaloMask;
			Member->OcclusionRefreshMask = 0;
			SetReceipt(*Member, InOwner.Sync->Step.Load());
#if !UE_BUILD_SHIPPING
			if (Member->bInstalledEmpty) ++EmptyReceipts;
			else ++NonemptyReceipts;
#endif
		}
		InstallEvidence(Member->Section, *Member, !bInCurrent);
	}
#if !UE_BUILD_SHIPPING
	if (bInCurrent)
	{
		static uint64 CommitCount = 0;
		if (++CommitCount <= 8 || CommitCount % 64 == 0)
			UE_LOG(LogTemp, Display, TEXT("Voxel collision group committed: groups=%llu sideCells=%d nonemptyMask=%u input=%s anchor=%s"),
				CommitCount, VoxelCollisionGroup::SideCells, uint32(Nonempty),
				InOwner.SyncPrepared->FineGeometry ? TEXT("shared") : TEXT("exact"), *InOwner.Section.ToString());
	}
#endif
}

void FVoxelCollisionPresenter::ResetGroup(FBodyRecord& InOwner, const FGuid& InRejectedGeometry)
{
	for (int32 Index = 0; Index < VoxelCollisionGroup::MemberCount; ++Index)
	{
		auto* Member = FindBody(VoxelCollisionGroup::Member(InOwner.Section, Index));
		check(Member);
		Member->GroupAnchor.Reset();
		Member->bGroupInvalidated = false;
		Member->RejectedGroupGeometry = InRejectedGeometry;
		Member->bHasFailure = false;
		Member->EvidenceLease.Reset();
		Control->Activate(*Member);
	}
}

void FVoxelCollisionPresenter::RequestCollision(const FIntVector& InSection, const uint64 InRevision,
	const FVoxelExactDemand& InPlannedDemand, const TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe>& InReadyGeometry)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionRequest);
	FVoxelExactDemand Demand = InPlannedDemand;
	Demand.ServicePriority = Module.GetSectionUpdatePriority(InSection, Demand.ServicePriority);
	const auto* Data = Module.GetRuntime()->FindSection(InSection);
	const bool bCanUseEarlyFineGeometry = UsesClientFineGeometry(Module);
	if (!IsCollisionSectionCurrent(Data, bCanUseEarlyFineGeometry)) return;
	if (!Module.IsAuthority())
	{
		const auto* Replica = Module.GetOverlayReplica();
		uint64 Revision = 0;
		TSharedPtr<const FVoxelOverlaySnapshot, ESPMode::ThreadSafe> Overlay;
		if (!Replica || !Replica->LookupSection(InSection, Revision, Overlay) || Data->CommittedRevision != Revision) return;
		for (uint8 Face = 0; Face < 6; ++Face)
		{
			const FIntVector Neighbor = InSection + VoxelCoord::Direction(Face);
			const auto* NeighborData = Module.GetRuntime()->FindSection(Neighbor);
			if (!NeighborData || NeighborData->Status != EVoxelSectionStatus::DataReady) continue;
			if (!Replica->LookupSection(Neighbor, Revision, Overlay) || NeighborData->CommittedRevision != Revision) return;
		}
	}
	const auto Stamp = CaptureInputStamp(InSection);
	check(Stamp.Revision == InRevision);
	if (Scheduler.Has(Stamp, EVoxelTaskKind::BuildCollision)) return;
	bool bFineGeometryExpected = false;
	const auto* View = Module.GetViewManager();
	const auto FineGeometry = InReadyGeometry ? InReadyGeometry : View ? View->FindFineCollisionGeometry(InSection, bFineGeometryExpected) : nullptr;
	const bool bRequiresFineGeometry = bCanUseEarlyFineGeometry;
	if (!FineGeometry && (bRequiresFineGeometry || Data->Status != EVoxelSectionStatus::DataReady)) return;
	const bool bCanBuildCriticalGroup = Module.GetViewSettings().Fine.MaximumPageLevel == 1 &&
		RequiresImmediateCollision(Demand) &&
		HasCollisionGroupDemand(VoxelCollisionGroup::Anchor(InSection), Module.GetCurrentInterest().Exact);
	if (bFineGeometryExpected && !FineGeometry && !bCanBuildCriticalGroup) return;
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Data->Incarnation, InSection, ++NextLeaseSerial);
	const auto Resources = Scheduler.GetTerrainResources();
	FBodyRecord* Body = FindOrAddBody(Consumer);
	if (!Body)
	{
		if (bRequiresFineGeometry) StandaloneDemandRevision.Reset();
		return;
	}
	if (Body->GroupAnchor || Body->bRetiring || Body->Sync || Body->PreparingComponent ||
		(Body->bHasFailure && Body->FailedStamp == Stamp)) return;
	if (Body->RequestedStamp != Stamp)
	{
		Body->bCapacityBlocked = false;
		Body->AdmissionConsumer = {};
		Body->RequestedStamp = Stamp;
		Body->bHasFailure = false;
		Body->QueuedAt = FPlatformTime::Seconds();
	}
	if ((Body->Prepared && Body->PreparedStamp == Stamp) ||
		(Body->SyncPrepared && Body->InstalledStamp == Stamp)) return;
	if (!bRequiresFineGeometry && TryPrepareGroup(InSection, FineGeometry, Demand)) return;
	if (FineGeometry)
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Staged,
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionCollisionResult>(), Lease))
		{
			if (bRequiresFineGeometry) Control->Activate(*Body);
			return;
		}
		auto Shared = VoxelBoundedAllocation::MakeWorkerShared<FVoxelSectionCollisionResult>(Lease);
		Shared->ResourceLease = MoveTemp(Lease);
		Shared->Stamp = Stamp;
		if (Shared->BindFineGeometry(FineGeometry, InSection))
		{
			// 单机的一组恰是一个 8 米区段。直接发布刚校验的 CPU 几何，避免再枚举整组和重读几何。
			static_assert(VoxelCollisionGroup::MemberCount == 1 && VoxelCollisionGroup::SideCells == VoxelBlock::Size);
			const bool bStandaloneGroup = bRequiresFineGeometry && Module.GetViewSettings().Fine.MaximumPageLevel == 1 &&
				(Demand.bCollision || Demand.bWarmupCollision) && HasCollisionGroupDemand(InSection, Module.GetCurrentInterest().Exact);
			if (bStandaloneGroup)
			{
				Body->GroupAnchor = InSection;
				Body->bGroupInvalidated = false;
			}
			Body->AdmissionConsumer = {};
			Body->bCapacityBlocked = false;
			Body->RequestedUnknownHaloMask = 0;
			Body->OcclusionRefreshMask = 0;
			Body->Prepared = MoveTemp(Shared);
			Body->PreparedStamp = Stamp;
			Body->bHasFailure = false;
			Control->Activate(*Body);
#if !UE_BUILD_SHIPPING
			++SharedMeshBuilds;
			if (bStandaloneGroup) ++Control->SharedMeshGroupsPrepared;
			if (Body->Prepared->IsEmpty()) ++EmptyBuilds;
			else ++NonemptyBuilds;
#endif
			return;
		}
	}
	if (bRequiresFineGeometry || Data->Status != EVoxelSectionStatus::DataReady) return;
	if (!Body->AdmissionConsumer.IsValid()) Body->AdmissionConsumer = Consumer;
	if (Body->bCapacityBlocked)
	{
		uint64 Current = 0;
		if (!Resources->TryGetReleaseVersionExcludingOwner(Body->CapacityConsumer, Current) || Current <= Body->CapacityVersion) return;
		Body->bCapacityBlocked = false;
	}
	const uint64 InputBytes = VoxelBoundedAllocation::InitialGrowBytes<uint32>(VoxelBlock::Volume) +
		6 * VoxelBoundedAllocation::InitialGrowBytes<uint32>(VoxelBlock::FaceArea) + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionSnapshot>();
	const uint64 OutputBytes = FVoxelCollisionBuilder::MaximumOutputBytes();
	FVoxelTaskRequest Request;
	Request.Kind = EVoxelTaskKind::BuildCollision;
	Request.Stamp = Stamp;
	Request.ServiceBand = Demand.ServicePriority.Band;
	Request.SourceStableKey = Demand.ServicePriority.SourceStableKey;
	Request.SourcePriority = Demand.ServicePriority.SourcePriority;
	Request.DistanceScore = Demand.ServicePriority.DistanceCells;
	Request.ForwardScore = Demand.ServicePriority.ForwardScore;
	Request.WorkClass = FVoxelTerrainWorkSelection::IsNear(Request.ServiceBand) ? EVoxelWorkClass::Critical :
		Request.ServiceBand == EVoxelTerrainServiceBand::P6 ? EVoxelWorkClass::Background : EVoxelWorkClass::Interactive;
	Request.FirstRunnableSeconds = Body->QueuedAt;
	Request.InputBytes = InputBytes;
	Request.ReservedBytes = OutputBytes;
	if (!Scheduler.HasCompletionCapacity(FVoxelTaskScheduler::ResolveServicePriority(Request).Band)) return;
	if (!Scheduler.CanEnqueue(Request))
	{
		if (Scheduler.IsTerminal({Request.Kind, Stamp}))
		{
			Body->FailedStamp = Stamp;
			Body->bHasFailure = true;
		}
		return;
	}
	const auto AdmissionConsumer = Body->AdmissionConsumer;
	const uint64 BeforeInput = Resources->ReleaseVersionExcludingOwner(AdmissionConsumer);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InputLease, OutputLease;
	auto Admission = Resources->TryAcquire(AdmissionConsumer, EVoxelTerrainResourcePool::Input, InputBytes, InputLease);
	if (Admission == EVoxelTerrainResourceAdmission::Granted)
	{
		Admission = Resources->TryAcquire(AdmissionConsumer, EVoxelTerrainResourcePool::Staged,
			OutputBytes, OutputLease, 0, InputLease->Bytes(), 1);
	}
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked)
		{
			Body->bCapacityBlocked = true;
			Body->CapacityConsumer = AdmissionConsumer;
			Body->CapacityVersion = BeforeInput;
		}
		else
		{
			Body->FailedStamp = Stamp;
			Body->bHasFailure = true;
		}
		return;
	}
	auto Snapshot = VoxelBoundedAllocation::MakeWorkerShared<FVoxelSectionSnapshot>(InputLease);
	if (!Module.GetRuntime()->CaptureSnapshot(InSection, *Snapshot, InputLease)) return;
	uint8 UnknownHaloMask = 0;
	for (int32 Face = 0; Face < 6; ++Face)
	{
		if (!Snapshot->Known[Face]) UnknownHaloMask |= uint8(1u << Face);
	}
	Request.SetRequiredBindingInput(InputLease->Bytes(), 2);
	auto Execute = [Snapshot, Registry = Module.GetRegistry(), Shapes = Module.GetShapes(), BlockSizeCm = Module.BlockSize(), InputLease, OutputLease, Stamp]
		(const TAtomic<bool>& InCancel)
	{
		FVoxelTaskResult Result;
		Result.Collision = VoxelBoundedAllocation::MakeWorkerShared<FVoxelSectionCollisionResult>(OutputLease);
		Result.Collision->ResourceLease = OutputLease;
		Result.Collision->Stamp = Stamp;
		Result.bSuccess = Registry && Shapes && FVoxelCollisionBuilder::Build(*Snapshot, *Registry, *Shapes, *Result.Collision, &InCancel, BlockSizeCm);
		return Result;
	};
	FString BindingError;
	const auto BindingConsumer = Scheduler.GetControlConsumer();
	const uint64 BeforeBinding = Resources->ReleaseVersionExcludingOwner(BindingConsumer);
	const bool bBound = Request.BindExecute(Resources, BindingConsumer, MoveTemp(Execute), BindingError);
	const bool bAccepted = bBound && Scheduler.Enqueue(MoveTemp(Request));
	Body = FindBody(InSection);
	if (!Body || Body->RequestedStamp != Stamp || Body->AdmissionConsumer != AdmissionConsumer) return;
	if (bAccepted)
	{
		Body->RequestedUnknownHaloMask = UnknownHaloMask;
		// 邻区已再次卸载时不循环重建；下次真实就绪通知会重新唤醒。
		Body->OcclusionRefreshMask &= uint8(~UnknownHaloMask);
		return;
	}
	// 未入队的快照和租约随本次尝试释放。
	if (BindingError.StartsWith(TEXT("CapacityBlocked")))
	{
		Body->bCapacityBlocked = true;
		Body->CapacityConsumer = BindingConsumer;
		Body->CapacityVersion = BeforeBinding;
	}
	else if (Request.Blocked == EVoxelTaskBlockReason::InputMemory || Request.Blocked == EVoxelTaskBlockReason::Memory)
	{
		Body->bCapacityBlocked = true;
		Body->CapacityConsumer = AdmissionConsumer;
		Body->CapacityVersion = BeforeInput;
	}
	else if (!bBound || Request.Blocked == EVoxelTaskBlockReason::Oversized || Request.Blocked == EVoxelTaskBlockReason::TerminalFailure)
	{
		Body->FailedStamp = Stamp;
		Body->bHasFailure = true;
	}
}

void FVoxelCollisionPresenter::InvalidateSection(const FIntVector& InSection)
{
	ON_SCOPE_EXIT { Module.NotifyCollisionChanged(InSection); };
	if (auto* Body = FindBody(InSection))
	{
		if (Body->GroupAnchor)
		{
			auto* Owner = FindBody(Body->GroupAnchor.GetValue());
			check(Owner);
			Owner->bGroupInvalidated = true;
			Control->Activate(*Owner);
			const FIntVector Anchor = Owner->Section;
			Scheduler.CancelMatching([&Anchor](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp)
			{
				return Kind == EVoxelTaskKind::BuildCollision && Stamp.Section == Anchor;
			});
			return;
		}
		Body->bHasFailure = false;
		Body->AdmissionConsumer = {};
		Body->bCapacityBlocked = false;
		Control->Activate(*Body);
	}
	Scheduler.CancelMatching([&InSection](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp)
	{
		return Kind == EVoxelTaskKind::BuildCollision && Stamp.Section == InSection;
	});
}

void FVoxelCollisionPresenter::InvalidateNeighbors(const FIntVector& InSection)
{
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		for (const int32 Direction : {-1, 1})
		{
			const int64 Coordinate = int64(InSection[Axis]) + Direction;
			if (Coordinate < MIN_int32 || Coordinate > MAX_int32) continue;
			FIntVector Neighbor = InSection;
			Neighbor[Axis] = int32(Coordinate);
			if (!FindBody(Neighbor)) continue;
			InvalidateSection(Neighbor);
		}
	}
}

void FVoxelCollisionPresenter::NotifySectionDataReady(const FIntVector& InSection)
{
	QueueReadySection(InSection);
	if (!Control) return;
	for (int32 Face = 0; Face < 6; ++Face)
	{
		const int32 Axis = Face / 2;
		const int32 Direction = (Face & 1) ? -1 : 1;
		const int64 Coordinate = int64(InSection[Axis]) - Direction;
		if (Coordinate < MIN_int32 || Coordinate > MAX_int32) continue;
		FIntVector Neighbor = InSection;
		Neighbor[Axis] = int32(Coordinate);
		auto* Body = FindBody(Neighbor);
		const uint8 Mask = uint8(1u << Face);
		if (!Body || !((Body->RequestedUnknownHaloMask | Body->InstalledUnknownHaloMask) & Mask)) continue;
		if (Body->GroupAnchor)
		{
			InvalidateSection(Neighbor);
			continue;
		}
		Body->OcclusionRefreshMask |= Mask;
		Control->Activate(*Body);
	}
}

void FVoxelCollisionPresenter::NotifyFineGeometryReady(const FVoxelFineShardKey& InKey)
{
	const int32 Side = InKey.SideCells / VoxelBlock::Size;
	if (Side <= 0 || Side > 4 || InKey.SideCells % VoxelBlock::Size != 0) return;
	const FIntVector First = InKey.Min / VoxelBlock::Size;
	if (InKey.SideCells == VoxelCollisionGroup::SideCells && Module.GetViewSettings().Fine.MaximumPageLevel == 1 &&
		HasCollisionGroupDemand(First, Module.GetCurrentInterest().Exact))
	{
		QueueReadySection(First);
		return;
	}
	for (int32 Z = 0; Z < Side; ++Z)
		for (int32 Y = 0; Y < Side; ++Y)
			for (int32 X = 0; X < Side; ++X)
				QueueReadySection(First + FIntVector(X, Y, Z));
}

void FVoxelCollisionPresenter::QueueReadySection(const FIntVector& InSection)
{
	const auto& Demands = Module.GetCurrentInterest().Exact;
	const FIntVector Anchor = VoxelCollisionGroup::Anchor(InSection);
	const bool bGroup = Module.GetViewSettings().Fine.MaximumPageLevel == 1 && HasCollisionGroupDemand(Anchor, Demands);
	const FIntVector Key = bGroup ? Anchor : InSection;
	if (!IsDemanded(Key)) return;
	const auto* Data = FindSectionForCollision(Key, true);
	const bool bCanUseEarlyFineGeometry = UsesClientFineGeometry(Module);
	if (!IsCollisionSectionCurrent(Data, bCanUseEarlyFineGeometry) ||
		(bGroup && !HasCollisionGroupSections(*Module.GetRuntime(), Anchor, bCanUseEarlyFineGeometry))) return;
	if (const auto* Existing = FindBody(Key); Existing &&
		(Existing->bActive || Existing->GroupAnchor || (IsReady(Key, Data, Existing) && Existing->OcclusionRefreshMask == 0))) return;
	if (const auto* View = Module.GetViewManager())
	{
		bool bExpected = false;
		const auto Geometry = View->FindFineCollisionGeometry(Key, bExpected);
		const auto* Demand = FindCollisionDemand(Key, Demands);
		if (!Geometry && (bCanUseEarlyFineGeometry || (bExpected && !(bGroup && Demand && RequiresImmediateCollision(*Demand)))))
		{
			// 先尝试完成有完整 Exact 空气证据的组；其他组仍等待正常的近景几何输入。
			if (!bCanUseEarlyFineGeometry && bGroup && Demand && Module.IsAuthority()) TryPrepareGroup(Key, nullptr, *Demand);
			return;
		}
		if (bCanUseEarlyFineGeometry && Geometry && Demand && (Demand->bCollision || Demand->bWarmupCollision))
		{
			// 几何到达或区段就绪时只登记不可变输入，烹饪、旧体替换和 Chaos 回执依旧在 Tick 的预算内。
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionGeometryReadyAdmission);
			RequestCollision(Key, Data->CommittedRevision, *Demand, Geometry);
			if (const auto* Body = FindBody(Key); Body && Body->Prepared) return;
		}
	}
	const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, OwnerId, Data->Incarnation, Key, ++NextLeaseSerial);
	if (auto* Body = FindOrAddBody(Consumer))
	{
		if (Body->RequestedStamp.OwnerIncarnation == 0) Body->RequestedStamp = CaptureInputStamp(Key);
		Control->Activate(*Body);
	}
	else if (bCanUseEarlyFineGeometry) StandaloneDemandRevision.Reset();
}

bool FVoxelCollisionPresenter::IsReady(const FIntVector& InSection) const
{
	const auto* Data = Module.GetRuntime() ? Module.GetRuntime()->FindSection(InSection) : nullptr;
	const auto* Body = FindBody(InSection);
	return IsReady(InSection, Data, Body);
}

#if !UE_BUILD_SHIPPING
FString FVoxelCollisionPresenter::DescribePendingCollision(const FIntVector& InSection) const
{
	const auto* Demand = FindCollisionDemand(InSection, Module.GetCurrentInterest().Exact);
	const auto* Body = FindBody(InSection);
	const auto* Data = Module.GetRuntime()->FindSection(InSection);
	FString Result = FString::Printf(TEXT("demand=%d warmup=%d critical=%d simulation=%d band=%d data=%d materialized=%d"),
		Demand && Demand->bCollision, Demand && Demand->bWarmupCollision, Demand && Demand->bMovementCriticalCollision,
		Demand && Demand->bSimulation, Demand ? int32(Demand->ServicePriority.Band) : -1,
		Data ? int32(Data->Status) : -1, Data && Data->HasMaterializedBase());
	if (!Body || !Data) return Result + TEXT(" body=0");
	const FVoxelTaskStamp Stamp = CaptureInputStamp(InSection);
	return Result + FString::Printf(TEXT(" body=1 active=%d group=%d invalidated=%d installed=%d empty=%d native=%d receipt=%d prepared=%d sync=%d retiring=%d task=%d requested=%d capacity=%d failure=%d refresh=%u"),
		Body->bActive, Body->GroupAnchor.IsSet(), Body->bGroupInvalidated, Body->bInstalled, Body->bInstalledEmpty,
		Body->Component && Body->Component->HasInstalledPhysics(), Body->Receipt.MatchesInput(Stamp, SceneEpoch),
		Body->Prepared.IsValid(), Body->Sync.IsValid(), Body->bRetiring, Scheduler.Has(Stamp, EVoxelTaskKind::BuildCollision),
		Body->RequestedStamp == Stamp, Body->bCapacityBlocked, Body->bHasFailure, uint32(Body->OcclusionRefreshMask));
}
#endif

bool FVoxelCollisionPresenter::HasCurrentCollisionFailure(const FIntVector& InSection) const
{
	check(IsInGameThread());
	const FVoxelWorldRuntime* Runtime = Module.GetRuntime();
	if (!Runtime || Runtime->Epoch() != WorldEpoch || Module.GetWorldEpoch() != WorldEpoch ||
		!Module.GetRegistry() || !Module.GetShapes() || !IsDemanded(InSection))
	{
		return false;
	}
	const FVoxelSection* Data = Runtime->FindSection(InSection);
	const FBodyRecord* Body = FindBody(InSection);
	const bool bFromFineGeometry = UsesClientFineGeometry(Module);
	if (!IsCollisionSectionCurrent(Data, bFromFineGeometry) || !Body || !Body->bHasFailure ||
		Body->bRetiring || Body->bCapacityBlocked || IsReady(InSection, Data, Body))
	{
		return false;
	}
	const FVoxelTaskStamp CurrentStamp = CaptureInputStamp(InSection);
	if (Body->RequestedStamp != CurrentStamp || Body->FailedStamp != CurrentStamp)
	{
		return false;
	}
	if (Scheduler.Has(CurrentStamp, EVoxelTaskKind::BuildCollision) ||
		(Body->Prepared && Body->PreparedStamp == CurrentStamp) ||
		(Body->Sync && Body->InstalledStamp == CurrentStamp))
	{
		return false;
	}
	return true;
}

bool FVoxelCollisionPresenter::IsReadyEmpty(const FIntVector& InSection) const
{
	const auto* Data = Module.GetRuntime() ? Module.GetRuntime()->FindSection(InSection) : nullptr;
	const auto* Body = FindBody(InSection);
	return IsReady(InSection, Data, Body) && Body->bInstalledEmpty;
}

bool FVoxelCollisionPresenter::IsReady(const FIntVector& InSection, const FVoxelSection* InData, const FBodyRecord* InBody) const
{
	if (!InBody || !InBody->bInstalled || !IsCollisionSectionCurrent(InData, InBody->bInstalledFromFineGeometry) ||
		(InBody->InstalledOverlayVersion && !Module.IsOverlayVersionCurrent(InBody->InstalledOverlayVersion))) return false;
	if (InBody->GroupAnchor)
	{
		const auto* Owner = FindBody(InBody->GroupAnchor.GetValue());
		if (!Owner || Owner->bGroupInvalidated || !Owner->bInstalled) return false;
		if (Owner->Component ? !Owner->Component->HasInstalledPhysics() : !Owner->bInstalledEmpty) return false;
	}
	else if (!((InBody->bInstalledEmpty && !InBody->Component) ||
		(InBody->Component && InBody->Component->HasInstalledPhysics()))) return false;
	// 同一个 PT 回执同步写入 Body 和不可变 Coverage；热路径无需再次遍历覆盖树。
	return InBody->Receipt.MatchesInput(CaptureInputStamp(InSection), SceneEpoch);
}

TSharedPtr<const FVoxelCollisionCoverageSnapshot, ESPMode::ThreadSafe> FVoxelCollisionPresenter::CaptureSnapshot() const
{
	return Coverage;
}

bool FVoxelCollisionPresenter::CaptureCurrentReceipt(const FIntVector& InSection,
	FVoxelPhysicsReceipt& OutReceipt) const
{
	if (!IsReady(InSection)) return false;
	const auto* Receipt = Coverage ? Coverage->Find(InSection) : nullptr;
	if (!Receipt || !Receipt->MatchesInput(CaptureInputStamp(InSection), SceneEpoch)) return false;
	OutReceipt = *Receipt;
	return true;
}

void FVoxelCollisionPresenter::Reset()
{
	check(IsInGameThread());
	// 明确 StopWorld 的解绑必须先完成，随后新世界才可在同一 Scene 安装。
	// 原生 Actor/Setup/物理租约由既有 NativeTicket 等真实销毁证明，不依赖这里的控制记录。
	for (auto* Body = Control ? Control->Index.GetHead() : nullptr; Body; Body = Body->Next)
	{
		if (Body->Component) Body->Component->DestroyComponent();
		if (Body->PreparingComponent) Body->PreparingComponent->DestroyComponent();
		if (Body->RetiringComponent) Body->RetiringComponent->DestroyComponent();
		Body->Component.Reset();
		Body->PreparingComponent.Reset();
		Body->RetiringComponent.Reset();
	}
	// 根的删除任务在创建时已授予；全部控制 backing、结果和证据树在 Worker 释放。
	Control.Reset();
	Coverage.Reset();
	DemandCursor = 0;
	CriticalDemandCursor = 0;
	StandaloneDemandRevision.Reset();
	StandaloneDiscoveryRemaining = 0;
#if !UE_BUILD_SHIPPING
	NextActiveDiagnostic = 0.0;
	EmptyBuilds = NonemptyBuilds = SharedMeshBuilds = EmptyReceipts = NonemptyReceipts = 0;
#endif
	Selection.Reset();
}
