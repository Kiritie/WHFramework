#include "Voxel/Streaming/VoxelInterestRuntime.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Rendering/VoxelCoarseFootprint.h"
#include "Voxel/Streaming/VoxelInterestManager.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

uint64 FVoxelInterestDelta::GetAllocatedBytes() const
{
	using VoxelGenerationAllocation::AllocatedBytes;
	return AllocatedBytes(AddedExact) + AllocatedBytes(RemovedExact) +
		AllocatedBytes(AddedSimulation) + AllocatedBytes(RemovedSimulation) +
		AllocatedBytes(AddedFine) + AllocatedBytes(RemovedFine) +
		AllocatedBytes(FineResidency.Added) + AllocatedBytes(FineResidency.Removed) + AllocatedBytes(FineResidency.Retained) +
		AllocatedBytes(AddedSurface) + AllocatedBytes(RemovedSurface) +
		AllocatedBytes(AddedMacro) + AllocatedBytes(RemovedMacro) + AllocatedBytes(ChangedGeometry);
}

namespace
{
	constexpr int32 RuntimeInterestSectionSide = VoxelBlock::Size;

	bool ReachedCoarseReplanDistance(const FIntVector& InCenter, const FIntVector& InStageCenter, const int32 InStep)
	{
		const double DX = double(InCenter.X) - InStageCenter.X;
		const double DY = double(InCenter.Y) - InStageCenter.Y;
		return FMath::Square(DX) + FMath::Square(DY) >= FMath::Square(double(InStep));
	}

	struct FSectionChangeCounts
	{
		int32 Exact = 0;
		int32 Simulation = 0;
		int32 Fine = 0;

		uint64 Bytes() const
		{
			return VoxelBoundedAllocation::SetBytes<FIntVector>(Exact) + VoxelBoundedAllocation::SetBytes<FIntVector>(Simulation) +
				VoxelBoundedAllocation::SetBytes<FIntVector>(Fine);
		}
	};

	FSectionChangeCounts CountSectionChanges(const TMap<FIntVector, FVoxelExactDemand>& Desired,
		const TMap<FIntVector, FVoxelExactDemand>& Other)
	{
		FSectionChangeCounts Counts;
		for (const auto& Pair : Desired)
		{
			const auto* Existing = Other.Find(Pair.Key);
			Counts.Exact += Existing == nullptr;
			Counts.Simulation += Pair.Value.bSimulation && (!Existing || !Existing->bSimulation);
			Counts.Fine += Pair.Value.bFineRender && (!Existing || !Existing->bFineRender);
		}
		return Counts;
	}

	template <typename KeyType, typename ValueType> bool SameRuntimeMap(const TMap<KeyType, ValueType>& InA, const TMap<KeyType, ValueType>& InB)
	{
		if (InA.Num() != InB.Num())
		{
			return false;
		}

		for (const auto& Pair : InA)
		{
			const ValueType* Other = InB.Find(Pair.Key);
			if (!Other || *Other != Pair.Value)
			{
				return false;
			}
		}
		return true;
	}

	void MergeDemand(FVoxelExactDemand& InOutDemand, const FVoxelExactDemand& InDemand,
		const FVoxelStreamingSource& InSource, const FIntVector& InKey)
	{
		InOutDemand.bData |= InDemand.bData;
		InOutDemand.bExact |= InDemand.bExact;
		InOutDemand.bCollision |= InDemand.bCollision;
		InOutDemand.bSimulation |= InDemand.bSimulation;
		InOutDemand.bFineRender |= InDemand.bFineRender;
		InOutDemand.bWarmupData |= InDemand.bWarmupData;
		InOutDemand.bWarmupCollision |= InDemand.bWarmupCollision;
		InOutDemand.bMovementCriticalFine |= InDemand.bMovementCriticalFine;
		InOutDemand.bMovementCriticalCollision |= InDemand.bMovementCriticalCollision;
		InOutDemand.bMovementCriticalData |= InDemand.bMovementCriticalData;
		InOutDemand.Priority = FMath::Min(InOutDemand.Priority, InSource.GetSchedulingPriority());
		const FVector Delta = FVector(InKey * RuntimeInterestSectionSide + FIntVector(RuntimeInterestSectionSide / 2) - InSource.Center);
		const double Distance = Delta.Size();
		InOutDemand.DistanceCells = FMath::Min(InOutDemand.DistanceCells, Distance);
		InOutDemand.HorizontalDistanceCells = FMath::Min(InOutDemand.HorizontalDistanceCells,
			FVector2D(Delta.X, Delta.Y).Size());
		const double Forward = Distance > UE_DOUBLE_SMALL_NUMBER
			? FVector::DotProduct(InSource.Direction.GetSafeNormal(), Delta / Distance) : 1.0;
		InOutDemand.ForwardScore = FMath::Max(InOutDemand.ForwardScore, Forward);
	}

	bool SameDemandSemantics(const FVoxelExactDemand& InA, const FVoxelExactDemand& InB)
	{
		return InA.bData == InB.bData && InA.bExact == InB.bExact && InA.bCollision == InB.bCollision && InA.bSimulation == InB.bSimulation &&
			   InA.bFineRender == InB.bFineRender && InA.bWarmupData == InB.bWarmupData &&
			   InA.bWarmupCollision == InB.bWarmupCollision && InA.bMovementCriticalCollision == InB.bMovementCriticalCollision &&
			   InA.bMovementCriticalFine == InB.bMovementCriticalFine && InA.bMovementCriticalData == InB.bMovementCriticalData;
	}

	template<typename KeyType>
	void Difference(const TSet<KeyType>& InPrevious, const TSet<KeyType>& InNext,
		TSet<KeyType>& OutAdded, TSet<KeyType>& OutRemoved)
	{
		for (const KeyType& Key : InNext)
		{
			if (!InPrevious.Contains(Key)) OutAdded.Add(Key);
		}
		for (const KeyType& Key : InPrevious)
		{
			if (!InNext.Contains(Key)) OutRemoved.Add(Key);
		}
	}

	template<typename KeyType>
	bool SameRuntimeSet(const TSet<KeyType>& InA, const TSet<KeyType>& InB)
	{
		if (InA.Num() != InB.Num()) return false;
		for (const KeyType& Key : InA)
		{
			if (!InB.Contains(Key)) return false;
		}
		return true;
	}

	bool SameFinePagePlan(
		const TSharedPtr<const FVoxelFinePagePlan, ESPMode::ThreadSafe>& InA, const TSharedPtr<const FVoxelFinePagePlan, ESPMode::ThreadSafe>& InB)
	{
		if (InA.IsValid() != InB.IsValid())
		{
			return false;
		}
		if (!InA)
		{
			return true;
		}

		return SameRuntimeSet(InA->Pages, InB->Pages) && SameRuntimeMap(InA->SectionOwners, InB->SectionOwners);
	}

	template<typename KeyType>
	bool SamePriorities(const TMap<KeyType, int32>& InA,
		const TMap<KeyType, int32>& InB)
	{
		if (InA.Num() != InB.Num()) return false;
		for (const auto& Pair : InA)
		{
			const int32* Value = InB.Find(Pair.Key);
			if (!Value || *Value != Pair.Value) return false;
		}
		return true;
	}
}

FIntVector FVoxelInterestRuntime::Snap3D(const FIntVector& InCell, const int32 InStep)
{
	return FIntVector(
		VoxelGeneration::FloorDivide(InCell.X, InStep) * InStep,
		VoxelGeneration::FloorDivide(InCell.Y, InStep) * InStep,
		VoxelGeneration::FloorDivide(InCell.Z, InStep) * InStep);
}

EVoxelSourceChange FVoxelInterestRuntime::ClassifySourceChange(const FVoxelStreamingSource& InA,
	const FVoxelStreamingSource& InB, const FVoxelViewSettings& InSettings, const FVoxelSourceInterest* InAccepted)
{
	const FVoxelStreamingSourceView& A = InA.View;
	const FVoxelStreamingSourceView& B = InB.View;
	const EVoxelSourceChange All = EVoxelSourceChange::Priority | EVoxelSourceChange::RuntimeDemand |
		EVoxelSourceChange::FineResidency | EVoxelSourceChange::PageLayout | EVoxelSourceChange::CoarseTopology;
	if (InA.Id != InB.Id || InA.RelocationSerial != InB.RelocationSerial ||
		InA.Capabilities != InB.Capabilities || InA.Purpose != InB.Purpose ||
		InA.bInheritWorldView != InB.bInheritWorldView)
	{
		return All;
	}
	EVoxelSourceChange Changed = EVoxelSourceChange::None;
	if (A.FineLevel0RadiusCells != B.FineLevel0RadiusCells ||
		A.FineLevel0VerticalHalfExtentCells != B.FineLevel0VerticalHalfExtentCells ||
		A.CollisionGuardRadiusCells != B.CollisionGuardRadiusCells ||
		A.FineRadiusCells != B.FineRadiusCells || A.FineVerticalHalfExtentCells != B.FineVerticalHalfExtentCells)
	{
		Changed |= EVoxelSourceChange::FineResidency | EVoxelSourceChange::RuntimeDemand |
			EVoxelSourceChange::PageLayout | EVoxelSourceChange::CoarseTopology;
	}
	if (InA.Center != InB.Center || InA.Direction != InB.Direction || InA.Priority != InB.Priority ||
		InA.GetSchedulingPriority() != InB.GetSchedulingPriority() || InA.bLocalView != InB.bLocalView ||
		InA.VelocityCellsPerSecond != InB.VelocityCellsPerSecond)
	{
		Changed |= EVoxelSourceChange::Priority;
	}
	const auto PredictionAnchor = [](const FVoxelStreamingSource& Source)
	{
		const FVector Predicted = FVector(Source.Center) + Source.VelocityCellsPerSecond * Source.View.FinePredictionSeconds;
		return FIntVector(FMath::FloorToInt(Predicted.X / 16.0), FMath::FloorToInt(Predicted.Y / 16.0), FMath::FloorToInt(Predicted.Z / 16.0));
	};
	if (Snap3D(InA.Center, 16) != Snap3D(InB.Center, 16) || PredictionAnchor(InA) != PredictionAnchor(InB) ||
		InA.ExactRadius != InB.ExactRadius || InA.CollisionRadius != InB.CollisionRadius ||
		InA.SimulationRadius != InB.SimulationRadius ||
		InA.MovementCriticalCollisionRadius != InB.MovementCriticalCollisionRadius ||
		A.FinePredictionSeconds != B.FinePredictionSeconds)
	{
		Changed |= EVoxelSourceChange::RuntimeDemand;
	}
	const FVoxelResolvedViewRanges Steps = VoxelViewLod::ResolveReplanSteps(InB, InSettings, InAccepted);
	if (Snap3D(InA.GetLayoutCenter(), InSettings.Fine.ShardSideCells * 2) != Snap3D(InB.GetLayoutCenter(), InSettings.Fine.ShardSideCells * 2))
	{
		Changed |= EVoxelSourceChange::PageLayout;
	}
	if (A.InitialChunkSideCells != B.InitialChunkSideCells)
	{
		Changed |= EVoxelSourceChange::PageLayout | EVoxelSourceChange::CoarseTopology;
	}
	const FIntVector PreviousCenter = InA.GetLayoutCenter();
	const FIntVector NextCenter = InB.GetLayoutCenter();
	const auto CrossedReplanDistance = [&](const int32 Stage, const int32 Step)
	{
		const FIntVector StageCenter = InAccepted && InAccepted->bHasStageCenters ? InAccepted->StageCenters[Stage] : PreviousCenter;
		return ReachedCoarseReplanDistance(PreviousCenter, StageCenter, Step) !=
			ReachedCoarseReplanDistance(NextCenter, StageCenter, Step);
	};
	if (InA.VerticalFovDegrees != InB.VerticalFovDegrees || InA.ViewportHeightPixels != InB.ViewportHeightPixels ||
		A.SurfaceRadiusCells != B.SurfaceRadiusCells || A.MacroRadiusCells != B.MacroRadiusCells ||
		CrossedReplanDistance(0, Steps.Surface) || CrossedReplanDistance(1, Steps.Macro))
	{
		Changed |= EVoxelSourceChange::CoarseTopology;
	}
	return Changed;
}

bool FVoxelInterestRuntime::NeedsUpdate(const FVoxelStreamingSource& InPrevious,
	const FVoxelStreamingSource& InCurrent, const FVoxelViewSettings& InSettings, const FVoxelSourceInterest* InAccepted)
{
	return ClassifySourceChange(InPrevious, InCurrent, InSettings, InAccepted) != EVoxelSourceChange::None;
}

bool FVoxelInterestRuntime::NeedsCoverageFeedback() const
{
	if (!SourceRoot) return false;
	for (const auto& Pair : SourceRoot->Values)
	{
		const auto& State = *Pair.Value;
		if (State.bHasFineResidency &&
			(State.bRequiresTravelBarrier || State.FineResidency.GetPending().IsSet())) return true;
	}
	return false;
}

bool FVoxelInterestRuntime::Update(TConstArrayView<FVoxelStreamingSource> InSources,
	const FVoxelWorldManifest& InManifest, const FVoxelViewSettings& InSettings,
	FVoxelInterestSet& OutInterest, FVoxelInterestDelta& OutDelta,
	bool& bOutSnapshot, const FVoxelFineResidencyFeedback* InFeedback, const FVoxelFineSectionLookup* InSectionLookup,
	const FVoxelFineShardLookup* InShardLookup)
{
	TSharedPtr<FVoxelInterestSet, ESPMode::ThreadSafe> Snapshot;
	const bool bChanged = UpdateSnapshot(InSources, InManifest, InSettings, Snapshot, OutDelta, bOutSnapshot, InFeedback,
		InSectionLookup, InShardLookup);
	if (Snapshot) OutInterest = *Snapshot;
	else if (LatestInterest) OutInterest = *LatestInterest;
	return bChanged;
}

bool FVoxelInterestRuntime::UpdateSnapshot(TConstArrayView<FVoxelStreamingSource> InSources,
	const FVoxelWorldManifest& InManifest, const FVoxelViewSettings& InSettings,
	TSharedPtr<FVoxelInterestSet, ESPMode::ThreadSafe>& OutInterest, FVoxelInterestDelta& OutDelta,
	bool& bOutSnapshot, const FVoxelFineResidencyFeedback* InFeedback, const FVoxelFineSectionLookup* InSectionLookup,
	const FVoxelFineShardLookup* InShardLookup)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_InterestRuntimeUpdate);
	OutInterest.Reset();
	static const FVoxelInterestSet EmptyInterest;
	const FVoxelInterestSet& PreviousInterest = LatestInterest ? *LatestInterest : EmptyInterest;
	OutDelta.Reset();
	LastPlanningError.Reset();
	bOutSnapshot = false;
	FString ConfigurationError;
	ON_SCOPE_EXIT
	{
		if (!bOutSnapshot && !ConfigurationError.IsEmpty()) LastPlanningError = ConfigurationError;
	};
	if (!VoxelViewLod::ValidateTopology(InSettings.Lod, ConfigurationError) || !InSettings.Fine.Validate(InSettings.DefaultSourceView, ConfigurationError))
	{
		UE_LOG(LogTemp, Error, TEXT("Invalid terrain policy; retaining previous interest: %s"), *ConfigurationError);
		OutInterest.Reset();
		return false;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> OutputMetadataLease;
	if (PlanningResources && !PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<FVoxelInterestSet>(), OutputMetadataLease))
	{ ConfigurationError = TEXT("CapacityBlocked: interest output metadata"); return false; }
	const auto MakeOutput = [&OutputMetadataLease](FVoxelInterestSet&& Value)
	{
		return OutputMetadataLease ? VoxelBoundedAllocation::MakeWorkerShared<FVoxelInterestSet>(OutputMetadataLease, MoveTemp(Value)) :
			MakeShared<FVoxelInterestSet, ESPMode::ThreadSafe>(MoveTemp(Value));
	};
	const bool bPolicyChanged = !bHasSettings || LatestCustomModelPaddingCells != CustomModelPaddingCells || !(LatestSettings.Lod == InSettings.Lod) ||
		!(LatestSettings.Fine == InSettings.Fine) || !(LatestSettings.Readiness == InSettings.Readiness) ||
		!(LatestSettings.Planning == InSettings.Planning);
	static const TMap<FGuid, TSharedPtr<const FSourceState, ESPMode::ThreadSafe>> EmptyStates;
	const auto& States = SourceRoot ? SourceRoot->Values : EmptyStates;
	const int64 MaximumStates = int64(States.Num()) + InSources.Num();
	if (MaximumStates > MAX_int32) { ConfigurationError = TEXT("Oversized: interest Source root"); return false; }
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> StateRootLease, ActiveLease;
	if (PlanningResources)
	{
		const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FSourceRoot>() +
			VoxelBoundedAllocation::MapBytes<FGuid, TSharedPtr<const FSourceState, ESPMode::ThreadSafe>>(int32(MaximumStates));
		if (Bytes > PlanningResources->Snapshot().Limits.InputBytes)
		{ ConfigurationError = TEXT("Oversized: interest Source root"); return false; }
		if (!PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Input, Bytes, StateRootLease) ||
			!PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Working,
				FMath::Max<uint64>(1, VoxelBoundedAllocation::SetBytes<FGuid>(InSources.Num())), ActiveLease))
		{ ConfigurationError = TEXT("CapacityBlocked: interest Source root"); return false; }
	}
	const auto CandidateRoot = StateRootLease ? VoxelBoundedAllocation::MakeWorkerShared<FSourceRoot>(StateRootLease) :
		MakeShared<FSourceRoot, ESPMode::ThreadSafe>();
	auto& CandidateStates = CandidateRoot->Values;
	CandidateStates.Reserve(int32(MaximumStates));
	for (const auto& Pair : States) CandidateStates.Add(Pair.Key, Pair.Value);
	TSet<FGuid> ActiveIds;
	ActiveIds.Reserve(InSources.Num());
	for (const FVoxelStreamingSource& Source : InSources)
	{
		if (!Source.Id.IsValid() || ActiveIds.Contains(Source.Id) || Source.Direction.ContainsNaN() ||
			Source.VelocityCellsPerSecond.ContainsNaN())
		{
			ConfigurationError = TEXT("InvalidRequest: interest source identity or numeric values");
			OutInterest.Reset();
			return false;
		}
		ActiveIds.Add(Source.Id);
	}
	bool bAnyChanged = false;
	bool bSourceChanged = false;
	bool bPlanChanged = bPolicyChanged || HasPlanningRetry();
	TSharedPtr<FVoxelFineResidencyLeases, ESPMode::ThreadSafe> CandidateLeases;
	TSharedPtr<FVoxelFinePageLayout, ESPMode::ThreadSafe> CandidateLayout;
	const auto EditLeases = [&]() -> FVoxelFineResidencyLeases*
	{
		if (!CandidateLeases)
		{
			const FVoxelFineResidencyLeases Empty;
			CandidateLeases = (FineLeases ? *FineLeases : Empty).Capture(PlanningResources, PlanningConsumer, ConfigurationError);
		}
		return CandidateLeases.Get();
	};
	const auto EditLayout = [&]() -> FVoxelFinePageLayout*
	{
		if (!CandidateLayout)
		{
			const FVoxelFinePageLayout Empty;
			CandidateLayout = (FineLayout ? *FineLayout : Empty).Capture(PlanningResources, PlanningConsumer, ConfigurationError);
		}
		return CandidateLayout.Get();
	};
	bool bResidencyChanged = false;
	bool bLayoutChanged = false;
	bool bLocalGuardChanged = false;
	bool bCoarsePlanChanged = bPlanChanged;
	if (bPolicyChanged)
	{
		if (!EditLeases()) return false;
		EditLeases()->Reset();
		if (!EditLayout() || !EditLayout()->Initialize(InSettings.Fine.MaximumPageLevel, InSettings.Fine.ShardSideCells,
			InSettings.Fine.FirstMergeDistanceCells, ConfigurationError))
		{
			OutInterest.Reset();
			return false;
		}
	}
	for (auto Iterator = CandidateStates.CreateIterator(); Iterator; ++Iterator)
	{
		if (!ActiveIds.Contains(Iterator.Key()))
		{
			TVoxelFineSetDelta<FVoxelFineShardKey> ResidencyDelta;
			if (!EditLeases() || !EditLeases()->TryRemoveSource(Iterator.Key(), ResidencyDelta, ConfigurationError) ||
				!EditLayout() || !EditLayout()->ApplyResidencyDelta(ResidencyDelta, ConfigurationError))
			{
				OutInterest.Reset();
				return false;
			}
			if (!EditLayout()->RemoveSource(Iterator.Key(), ConfigurationError)) return false;
			Iterator.RemoveCurrent();
			bAnyChanged = bPlanChanged = bCoarsePlanChanged = bResidencyChanged = bLayoutChanged = true;
		}
	}
	FVoxelInterestManager Manager;
	Manager.SetCustomModelPaddingCells(CustomModelPaddingCells);
	if (PlanningResources) Manager.BindResources(PlanningResources.ToSharedRef(), PlanningConsumer);
	for (const FVoxelStreamingSource& Source : InSources)
	{
		const auto* PreviousState = CandidateStates.Find(Source.Id);
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> StateLease;
		if (PlanningResources && !PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Input,
			VoxelBoundedAllocation::WorkerSharedBytes<FSourceState>(), StateLease))
		{ ConfigurationError = TEXT("CapacityBlocked: interest Source state"); return false; }
		const auto StateOwner = StateLease ?
			VoxelBoundedAllocation::MakeWorkerShared<FSourceState>(StateLease, PreviousState ? **PreviousState : FSourceState()) :
			MakeShared<FSourceState, ESPMode::ThreadSafe>(PreviousState ? **PreviousState : FSourceState());
		FSourceState& State = *StateOwner;
		if (PlanningResources) State.FineResidency.BindResources(PlanningResources.ToSharedRef(), PlanningConsumer);
		const uint64 AcceptedResidency = State.FineResidency.GetResidencyRevision();
		const bool bHadFineResidency = State.bHasFineResidency;
		const bool bRelocated = State.Source.RelocationSerial != Source.RelocationSerial;
		const EVoxelSourceChange Change = ClassifySourceChange(State.Source, Source, InSettings, PreviousInterest.Sources.Find(Source.Id));
		FVoxelStreamingSource PreviousAtCurrentCenter = State.Source;
		PreviousAtCurrentCenter.Center = Source.Center;
		PreviousAtCurrentCenter.InitialLayoutCenter = Source.InitialLayoutCenter;
		const bool bCoarseSettingsChanged = bPolicyChanged || EnumHasAnyFlags(
			ClassifySourceChange(PreviousAtCurrentCenter, Source, InSettings),
			EVoxelSourceChange::CoarseTopology);
		bool bRuntimeChanged = bPolicyChanged || EnumHasAnyFlags(Change, EVoxelSourceChange::RuntimeDemand);
		bSourceChanged |= Change != EVoxelSourceChange::None;
		const bool bFine = Source.Has(EVoxelStreamingCapability::FineVisual);
		if (bFine)
		{
			if (!InSettings.Fine.Validate(Source.View, ConfigurationError))
			{
				OutInterest.Reset();
				return false;
			}
			FVoxelFineMovementDelta Movement;
			if (bPolicyChanged || !State.bHasFineResidency || EnumHasAnyFlags(Change, EVoxelSourceChange::FineResidency))
			{
				FVoxelStreamingSource LayoutSource = Source;
				LayoutSource.Center = Source.GetLayoutCenter();
				if (!Manager.InitializeFineResidency(State.FineResidency, LayoutSource, InManifest, InSettings, ConfigurationError))
				{
					OutInterest.Reset();
					return false;
				}
				State.bHasFineResidency = true;
				bRuntimeChanged = true;
				bResidencyChanged = true;
			}
			if (!State.FineResidency.UpdateMovement(Source.Center, Source.VelocityCellsPerSecond, Source.View.FinePredictionSeconds,
				Movement, ConfigurationError, false))
			{
				OutInterest.Reset();
				return false;
			}
			bRuntimeChanged |= Movement.bGuardChanged;
			bLocalGuardChanged |= bHadFineResidency && Source.bLocalView &&
				Source.Has(EVoxelStreamingCapability::Collision) && Movement.bGuardChanged;
			const uint64 PreviousResidency = State.FineResidency.GetResidencyRevision();
			const uint64 PreviousRuntimeDemand = State.FineResidency.GetRuntimeDemandRevision();
			const bool bLocalMovement = !Source.InitialLayoutCenter && Source.bLocalView && Source.Has(EVoxelStreamingCapability::Collision);
			// 传送有独立的落点准备流程，移动安全从新落点开始取证。
			const FIntVector* PreviousProof = bRelocated ? &Source.Center :
				(InFeedback ? InFeedback->LastAcceptedPositions.Find(Source.Id) : nullptr);
			if (bLocalMovement && bHadFineResidency && !bRelocated && PreviousProof &&
				!State.FineResidency.TrackMovementCorridor(State.Source.Center, *PreviousProof, ConfigurationError))
			{
				OutInterest.Reset();
				return false;
			}
			FVoxelFineMigrationDecision Migration;
			if (!Source.InitialLayoutCenter && !State.FineResidency.PrepareWindow(Source.Center, Source.VelocityCellsPerSecond,
				InFeedback ? InFeedback->PreparationSeconds : InSettings.Fine.MinimumPreparationSeconds, Migration, ConfigurationError, false))
			{
				OutInterest.Reset();
				return false;
			}
			bool bTravelBarrier = true;
			State.MovementReceipt = {};
			if (InFeedback && InFeedback->WorldEpoch != 0 && InFeedback->CoverageRootSerial != 0)
			{
				FVoxelFineSafetyContext Safety;
				Safety.WorldEpoch = InFeedback->WorldEpoch;
				Safety.CoverageRootSerial = InFeedback->CoverageRootSerial;
				Safety.LastAcceptedPosition = PreviousProof ? *PreviousProof : FIntVector::ZeroValue;
				Safety.PredictionSeconds = Source.View.FinePredictionSeconds;
				const auto Coverage = [InFeedback, InSectionLookup](const FIntVector& Key)
				{
					return InSectionLookup ? (*InSectionLookup)(Key) : InFeedback->Sections.FindRef(Key);
				};
				FVoxelFineSafetyResult SafetyResult;
				if (PreviousProof &&
					State.FineResidency.EvaluateSafety(Safety, Coverage, SafetyResult, ConfigurationError, false, bLocalMovement))
				{
					bTravelBarrier = !SafetyResult.IsSafe();
					if (bLocalMovement) State.MovementReceipt = SafetyResult.Movement;
					if (bLocalMovement && !State.FineResidency.GetPending().IsSet()) State.FineResidency.ReleaseVerifiedReturn(SafetyResult);
					if (!Source.InitialLayoutCenter && State.FineResidency.GetPending().IsSet())
					{
						const uint64 Serial = State.FineResidency.GetPending()->Serial;
						if (bLocalMovement)
						{
							if (SafetyResult.bHistoryCovered && SafetyResult.bConnectionCovered)
							{
								State.FineResidency.AdoptVerifiedWindow(Serial, Safety.CoverageRootSerial, SafetyResult,
									true, nullptr, ConfigurationError, &State.MovementReceipt.FirstBlock);
							}
						}
						else if (!bTravelBarrier)
						{
							TVoxelFineSetDelta<FVoxelFineShardKey> Committed;
							State.FineResidency.CommitPending(Serial,
								[InFeedback, InShardLookup](const FVoxelFineShardKey& Key)
								{
									return InShardLookup ? (*InShardLookup)(Key) : InFeedback->Shards.FindRef(Key);
								},
								[&Coverage](const FIntVector& Key) { return Coverage(Key).bWholeCollisionCommitted; },
								Safety, Coverage, Committed, ConfigurationError, false);
						}
					}
				}
			}
			if (ConfigurationError.StartsWith(TEXT("CapacityBlocked")) || ConfigurationError.StartsWith(TEXT("Oversized"))) return false;
			ConfigurationError.Reset();
			const auto* PreviousSource = PreviousInterest.Sources.Find(Source.Id);
			bPlanChanged |= !PreviousSource || PreviousSource->bRequiresTravelBarrier != bTravelBarrier;
			bAnyChanged |= !PreviousSource || PreviousSource->MovementReceipt.bValid != State.MovementReceipt.bValid ||
				PreviousSource->MovementReceipt.Confirmed != State.MovementReceipt.Confirmed ||
				PreviousSource->MovementReceipt.FirstBlock != State.MovementReceipt.FirstBlock ||
				PreviousSource->MovementReceipt.HandoffDemands != State.MovementReceipt.HandoffDemands;
			State.bRequiresTravelBarrier = bTravelBarrier;
			bResidencyChanged |= PreviousResidency != State.FineResidency.GetResidencyRevision();
			bRuntimeChanged |= PreviousRuntimeDemand != State.FineResidency.GetRuntimeDemandRevision();
			bRuntimeChanged |= Source.Has(EVoxelStreamingCapability::Collision) &&
				AcceptedResidency != State.FineResidency.GetResidencyRevision();
			if (bPolicyChanged || !bHadFineResidency || AcceptedResidency != State.FineResidency.GetResidencyRevision())
			{
				TVoxelFineSetDelta<FVoxelFineShardKey> ResidencyDelta;
				if (!EditLeases() || !EditLeases()->TrySetSource(Source.Id, State.FineResidency.GetResidentShards(),
					ResidencyDelta, ConfigurationError)) return false;
				bResidencyChanged |= !ResidencyDelta.Added.IsEmpty() || !ResidencyDelta.Removed.IsEmpty();
				if (!EditLayout() || !EditLayout()->ApplyResidencyDelta(ResidencyDelta, ConfigurationError))
				{
					OutInterest.Reset();
					return false;
				}
			}
			if (bPolicyChanged || !bHadFineResidency || EnumHasAnyFlags(Change, EVoxelSourceChange::PageLayout))
			{
				if (!EditLayout() || !EditLayout()->SetSource(Source.Id, Source.GetLayoutCenter(), ConfigurationError)) return false;
			}
		}
		else if (State.bHasFineResidency)
		{
			TVoxelFineSetDelta<FVoxelFineShardKey> ResidencyDelta;
			if (!EditLeases() || !EditLeases()->TryRemoveSource(Source.Id, ResidencyDelta, ConfigurationError) ||
				!EditLayout() || !EditLayout()->ApplyResidencyDelta(ResidencyDelta, ConfigurationError))
			{
				OutInterest.Reset();
				return false;
			}
			if (!EditLayout()->RemoveSource(Source.Id, ConfigurationError)) return false;
			State.FineResidency.Reset();
			State.bHasFineResidency = false;
			State.bRequiresTravelBarrier = false;
			State.MovementReceipt = {};
			bResidencyChanged = true;
			bRuntimeChanged = true;
		}
		if (bRuntimeChanged || !State.Source.Id.IsValid())
		{
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ExactLease;
			if (PlanningResources && !PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Input,
				VoxelBoundedAllocation::WorkerSharedBytes<FVoxelInterestSet>(), ExactLease))
			{ ConfigurationError = TEXT("CapacityBlocked: source demand metadata"); return false; }
			const auto Exact = ExactLease ? VoxelBoundedAllocation::MakeWorkerShared<FVoxelInterestSet>(ExactLease) :
				MakeShared<FVoxelInterestSet, ESPMode::ThreadSafe>();
			Manager.BuildSourceExact(Source, InManifest, InSettings, *Exact, &PreviousInterest,
				State.bHasFineResidency ? &State.FineResidency : nullptr);
			if (!Exact->PlanningError.IsEmpty())
			{
				ConfigurationError = Exact->PlanningError;
				OutInterest.Reset();
				return false;
			}
			State.Exact = Exact;
			bAnyChanged = true;
		}
		const FVoxelResolvedViewRanges Steps = VoxelViewLod::ResolveReplanSteps(Source, InSettings, PreviousInterest.Sources.Find(Source.Id));
		const FIntVector LayoutCenter = Source.GetLayoutCenter();
		const bool bStoppedLocalObserver = Source.bLocalView && !Source.InitialLayoutCenter &&
			Source.Purpose == EVoxelStreamingSourcePurpose::Observer && Source.Has(EVoxelStreamingCapability::WorldVisual) &&
			!FMath::IsNearlyZero(State.Source.VelocityCellsPerSecond.SizeSquared2D()) &&
			FMath::IsNearlyZero(Source.VelocityCellsPerSecond.SizeSquared2D());
		const auto CenterNeedsUpdate = [&](const FIntVector& Center, const int32 Step)
		{
			if (bCoarseSettingsChanged || ReachedCoarseReplanDistance(LayoutCenter, Center, Step)) return true;
			// 移动时逐层跨过距离门槛才重排，停下后收敛到玩家实际所处的水平位置。
			return bStoppedLocalObserver && (LayoutCenter.X != Center.X || LayoutCenter.Y != Center.Y);
		};
		if (CenterNeedsUpdate(State.SurfacePlanCenter, Steps.Surface))
		{
			State.SurfacePlanCenter = LayoutCenter;
			bCoarsePlanChanged = true;
		}
		if (CenterNeedsUpdate(State.MacroPlanCenter, Steps.Macro))
		{
			State.MacroPlanCenter = LayoutCenter;
			bCoarsePlanChanged = true;
		}
		bPlanChanged |= bRuntimeChanged || bCoarsePlanChanged || bResidencyChanged;
		State.Source = Source;
		CandidateStates.Add(Source.Id, StateOwner);
	}
	while (CandidateLayout && CandidateLayout->IsPending())
	{
		FVoxelFinePageLayoutDelta LayoutDelta;
		CandidateLayout->Advance(64, LayoutDelta, &ConfigurationError, false);
		if (!ConfigurationError.IsEmpty()) return false;
		bLayoutChanged |= LayoutDelta.bChanged;
	}
	// 布局 Page 的合并、拆分只改变 Fine 呈现；稳定 Shard 驻留变化才修改粗域前驱。
	bCoarsePlanChanged |= bResidencyChanged;
	bPlanChanged |= bCoarsePlanChanged;
	bAnyChanged |= bPlanChanged || bSourceChanged;

	if (!bAnyChanged)
	{
		return false;
	}
	if (!bPlanChanged)
	{
		FVoxelInterestSet PriorityOnly;
		if (!Manager.CopyForPriority(PreviousInterest, PriorityOnly, ConfigurationError, bSourceChanged)) return false;
		for (const FVoxelStreamingSource& Source : InSources)
		{
			auto& Accepted = PriorityOnly.Sources.FindChecked(Source.Id);
			Accepted.Source = Source;
			Accepted.MovementReceipt = CandidateStates.FindChecked(Source.Id)->MovementReceipt;
		}
		if (bSourceChanged)
		{
			if (!Manager.RefreshPriorities(InSources, InSettings.DefaultSourceView.FineLevel0RadiusCells, PriorityOnly,
				ConfigurationError, PlanningResources, PlanningConsumer))
			{
				OutInterest.Reset();
				return false;
			}
			if (!Manager.BuildPublicationInputs(PriorityOnly, ConfigurationError)) return false;
			check(PrioritySerial < MAX_uint64);
			PriorityOnly.PriorityRevision = ++PrioritySerial;
		}
		SourceRoot = CandidateRoot;
		LatestSettings = InSettings;
		OutInterest = MakeOutput(MoveTemp(PriorityOnly));
		LatestInterest = OutInterest;
		if (LatestInterest && LatestInterest->CoarseCompositionLease) LatestInterest->CoarseCompositionLease->MarkPublished();
		bOutSnapshot = true;
		return false;
	}

	FVoxelInterestSet Prepared;
	const auto* AcceptedLayout = CandidateLayout ? CandidateLayout.Get() : FineLayout.Get();
	int64 ExactRows64 = 0, WarmupRows64 = 0, ShardRows64 = 0, PageShardRows64 = 0;
	uint64 SourceBytes = 0, PageBytes = 0;
	for (const auto& Pair : CandidateStates)
	{
		const auto& State = *Pair.Value;
		ExactRows64 += State.Exact->Exact.Num(); WarmupRows64 += State.Exact->Warmup.Num();
		if (State.bHasFineResidency) ShardRows64 += State.FineResidency.GetResidentShards().Num();
		for (const auto& Source : State.Exact->Sources)
		{
			SourceBytes += VoxelBoundedAllocation::SetBytes<FIntVector>(Source.Value.DataSections.Num()) +
				VoxelBoundedAllocation::SetBytes<FIntVector>(Source.Value.CollisionSections.Num()) +
				VoxelBoundedAllocation::SetBytes<FIntVector>(Source.Value.SimulationSections.Num());
		}
	}
	if (AcceptedLayout) for (const auto& Pair : AcceptedLayout->GetPages())
	{
		PageShardRows64 += Pair.Value.Shards.Num();
		PageBytes += VoxelBoundedAllocation::ArrayBytes<FVoxelFineShardKey>(Pair.Value.Shards.Num());
	}
	if (bUseFineGeometryForCollision) ShardRows64 += ExactRows64;
	if (ExactRows64 > MAX_int32 || WarmupRows64 > MAX_int32 || ShardRows64 > MAX_int32 || PageShardRows64 > MAX_int32)
	{ ConfigurationError = TEXT("Oversized: composed interest rows"); return false; }
	const int32 ExactRows = int32(ExactRows64), WarmupRows = int32(WarmupRows64), ShardRows = int32(ShardRows64);
	const int32 PageCount = AcceptedLayout ? AcceptedLayout->GetPages().Num() : 0;
	if (PlanningResources)
	{
		const uint64 Bytes = SourceBytes + PageBytes + VoxelBoundedAllocation::MapBytes<FGuid, FVoxelSourceInterest>(InSources.Num()) +
			VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelExactDemand>(ExactRows) +
			VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelExactDemand>(WarmupRows) +
			VoxelBoundedAllocation::MapBytes<FVoxelFineShardKey, FVoxelFineShardDemand>(ShardRows) +
			VoxelBoundedAllocation::MapBytes<FVoxelFinePageKey, FVoxelFineLayoutPage>(PageCount) +
			VoxelBoundedAllocation::MapBytes<FVoxelFineShardKey, FVoxelFinePageKey>(int32(PageShardRows64));
		if (Bytes > PlanningResources->Snapshot().Limits.InputBytes)
		{ ConfigurationError = TEXT("Oversized: composed interest containers"); return false; }
		if (!PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Input,
			FMath::Max<uint64>(1, Bytes), Prepared.CompositionLease))
		{ ConfigurationError = TEXT("CapacityBlocked: composed interest containers"); return false; }
	}
	Prepared.Sources.Reserve(InSources.Num()); Prepared.Exact.Reserve(ExactRows); Prepared.Warmup.Reserve(WarmupRows);
	Prepared.FineShardDemands.Reserve(ShardRows); Prepared.FineShardPages.Reserve(PageCount); Prepared.FineShardOwners.Reserve(int32(PageShardRows64));
	for (const FVoxelStreamingSource& Source : InSources)
	{
		const FSourceState& State = *CandidateStates.FindChecked(Source.Id);
		FVoxelSourceInterest& SourceInterest = Prepared.Sources.FindOrAdd(Source.Id);
		SourceInterest.Source = Source;
		SourceInterest.bHasStageCenters = true;
		SourceInterest.StageCenters[0] = State.SurfacePlanCenter;
		SourceInterest.StageCenters[1] = State.MacroPlanCenter;
		for (const FVoxelInterestSet* Layer : { State.Exact.Get() })
		{
			if (const FVoxelSourceInterest* Part = Layer->Sources.Find(Source.Id))
			{
				SourceInterest.DataSections.Reserve(Part->DataSections.Num());
				SourceInterest.CollisionSections.Reserve(Part->CollisionSections.Num());
				SourceInterest.SimulationSections.Reserve(Part->SimulationSections.Num());
				for (const FIntVector& Key : Part->DataSections) SourceInterest.DataSections.Add(Key);
				for (const FIntVector& Key : Part->CollisionSections) SourceInterest.CollisionSections.Add(Key);
				for (const FIntVector& Key : Part->SimulationSections) SourceInterest.SimulationSections.Add(Key);
			}
			for (const auto& Pair : Layer->Exact)
			{
				MergeDemand(Prepared.Exact.FindOrAdd(Pair.Key), Pair.Value, Source, Pair.Key);
			}
			for (const auto& Pair : Layer->Warmup)
			{
				FVoxelExactDemand& Demand = Prepared.Warmup.FindOrAdd(Pair.Key);
				Demand.bWarmupData |= Pair.Value.bWarmupData;
				Demand.bWarmupCollision |= Pair.Value.bWarmupCollision;
				Demand.bFineRender |= Pair.Value.bFineRender;
			}
		}
		if (State.bHasFineResidency)
		{
			if (!Manager.BuildFineShardDemand(Source, State.FineResidency, Prepared, ConfigurationError))
			{
				OutInterest.Reset();
				return false;
			}
			SourceInterest.bRequiresTravelBarrier = State.bRequiresTravelBarrier;
			SourceInterest.MovementReceipt = State.MovementReceipt;
		}
	}
	if (AcceptedLayout) for (const auto& Pair : AcceptedLayout->GetPages()) Prepared.FineShardPages.Add(Pair.Key, Pair.Value);
	for (const auto& Pair : Prepared.FineShardPages)
	{
		for (const FVoxelFineShardKey& Shard : Pair.Value.Shards) Prepared.FineShardOwners.Add(Shard, Pair.Key);
	}
	if (bUseFineGeometryForCollision)
	{
		for (const auto& Pair : Prepared.Exact)
		{
			if ((!Pair.Value.bCollision && !Pair.Value.bWarmupCollision) || Pair.Value.bFineRender) continue;
			const FIntVector Min = Pair.Key * VoxelBlock::Size;
			bool bHasVisualMesh = false;
			for (int32 Side = VoxelBlock::Size; Side <= 64 && !bHasVisualMesh; Side *= 2)
			{
				FIntVector Snapped;
				if (FVoxelFineSpatial::TrySnap(Min, Side, Snapped))
				{
					const auto* Existing = Prepared.FineShardDemands.Find({Snapped, Side});
					bHasVisualMesh = Existing && !Existing->bCollisionOnly;
				}
			}
			if (!bHasVisualMesh)
			{
				auto& Demand = Prepared.FineShardDemands.FindOrAdd({Min, VoxelBlock::Size});
				Demand.bCollisionOnly = true;
				Demand.bCriticalDependency = Pair.Value.bMovementCriticalCollision || Pair.Value.bWarmupCollision;
			}
		}
	}
	const bool bAllowPendingCoarse = !bPolicyChanged && PreviousInterest.PublicationRevision != 0 &&
		InSources.Num() == PreviousInterest.Sources.Num() &&
		Algo::AllOf(InSources, [&PreviousInterest](const FVoxelStreamingSource& Source)
		{
			const auto* Previous = PreviousInterest.Sources.Find(Source.Id);
			if (!Previous) return false;
			// 静止的传送预热源只提供近景和碰撞，可随玩家近景一起发布。
			const bool bStablePrewarm = !Source.Has(EVoxelStreamingCapability::WorldVisual) &&
				(Source.Purpose == EVoxelStreamingSourcePurpose::TravelPrewarm || Source.Purpose == EVoxelStreamingSourcePurpose::RespawnPrewarm) &&
				Source.InitialLayoutCenter == Previous->Source.InitialLayoutCenter && Source.Center == Previous->Source.Center;
			return (!Source.InitialLayoutCenter || bStablePrewarm) && Previous->Source.Capabilities == Source.Capabilities &&
				Previous->Source.Purpose == Source.Purpose && Previous->Source.View.SurfaceRadiusCells == Source.View.SurfaceRadiusCells &&
				Previous->Source.View.MacroRadiusCells == Source.View.MacroRadiusCells &&
				VoxelCoarseFootprint::GetRadius(Previous->Source, 0) == VoxelCoarseFootprint::GetRadius(Source, 0) &&
				VoxelCoarseFootprint::GetRadius(Previous->Source, 1) == VoxelCoarseFootprint::GetRadius(Source, 1);
		});
	// 初始窗口的近景/碰撞已有最终分区。先交给构建线程，粗域仍按同一组近景边界裁切。
	const bool bFirstFinePartition = PreviousInterest.Geometry.IsEmpty() && !Prepared.FineShardPages.IsEmpty() &&
		Algo::AnyOf(InSources, [](const FVoxelStreamingSource& Source)
		{
			return Source.InitialLayoutCenter.IsSet() && Source.bLocalView &&
				Source.Has(EVoxelStreamingCapability::FineVisual) && Source.Has(EVoxelStreamingCapability::WorldVisual);
		});
	const bool bPublishFineFirst = bCoarsePlanChanged &&
		(bFirstFinePartition || (bAllowPendingCoarse && (bResidencyChanged || bLayoutChanged || bLocalGuardChanged)));
	FVoxelInterestSet Next = Manager.Finalize(InSources, InManifest, InSettings, MoveTemp(Prepared), &PreviousInterest,
		bCoarsePlanChanged && !bPublishFineFirst, &CoarsePlanner, bAllowPendingCoarse);
	if (!Next.PlanningError.IsEmpty())
	{
		const bool bPlanningPending = Next.PlanningError.StartsWith(TEXT("PlanningPending"));
		if (bPlanningPending) LastPlanningError.Reset();
		else
		{
			LastPlanningError = Next.PlanningError;
			if (Next.PlanningError.StartsWith(TEXT("CapacityBlocked")))
			{
				UE_LOG(LogTemp, Verbose, TEXT("Terrain plan waiting for capacity; preserving committed interest: %s"), *Next.PlanningError);
			}
			else
			{
				UE_LOG(LogTemp, Error, TEXT("Terrain plan failed; preserving committed interest: %s"), *Next.PlanningError);
			}
		}
		OutInterest.Reset();
		return false;
	}
	for (auto& Pair : Next.FineShardDemands)
	{
		const auto* Previous = PreviousInterest.FineShardDemands.Find(Pair.Key);
		Pair.Value.FirstQueuedSeconds = Previous ? Previous->FirstQueuedSeconds :
			PlanningFirstQueuedSeconds > 0.0 ? PlanningFirstQueuedSeconds : FPlatformTime::Seconds();
		Pair.Value.QueueSequence = Previous ? Previous->QueueSequence : ++FineDemandSequence;
	}
	const auto AddedSections = CountSectionChanges(Next.Exact, PreviousInterest.Exact);
	const auto RemovedSections = CountSectionChanges(PreviousInterest.Exact, Next.Exact);
	int32 RetainedShards = 0;
	for (const auto& Pair : Next.FineShardDemands) RetainedShards += PreviousInterest.FineShardDemands.Contains(Pair.Key);
	const int32 AddedShards = Next.FineShardDemands.Num() - RetainedShards;
	const int32 RemovedShards = PreviousInterest.FineShardDemands.Num() - RetainedShards;
	if (PlanningResources)
	{
		const uint64 Bytes = AddedSections.Bytes() + RemovedSections.Bytes() +
			VoxelBoundedAllocation::SetBytes<FVoxelFineShardKey>(AddedShards) +
			VoxelBoundedAllocation::SetBytes<FVoxelFineShardKey>(RemovedShards) +
			VoxelBoundedAllocation::SetBytes<FVoxelFineShardKey>(RetainedShards) +
			VoxelBoundedAllocation::SetBytes<FVoxelSurfaceTileKey>(Next.Surface.Num()) + VoxelBoundedAllocation::SetBytes<FVoxelSurfaceTileKey>(PreviousInterest.Surface.Num()) +
			VoxelBoundedAllocation::SetBytes<FVoxelMacroTileKey>(Next.Macro.Num()) + VoxelBoundedAllocation::SetBytes<FVoxelMacroTileKey>(PreviousInterest.Macro.Num()) +
			VoxelBoundedAllocation::ArrayBytes<FVoxelTerrainSpatialKey>(Next.Geometry.Num());
		if (Bytes > PlanningResources->Snapshot().Limits.InputBytes)
		{ ConfigurationError = TEXT("Oversized: interest delta containers"); return false; }
		const int32 EventLease = AddedSections.Exact || RemovedSections.Exact || AddedSections.Simulation || RemovedSections.Simulation ? 1 : 0;
		if (!PlanningResources->Acquire(PlanningConsumer, EVoxelTerrainResourcePool::Input, FMath::Max<uint64>(1, Bytes), OutDelta.ResourceLease, EventLease))
		{ ConfigurationError = TEXT("CapacityBlocked: interest delta containers"); return false; }
	}
	OutDelta.AddedExact.Reserve(AddedSections.Exact);
	OutDelta.RemovedExact.Reserve(RemovedSections.Exact);
	OutDelta.AddedFine.Reserve(AddedSections.Fine);
	OutDelta.RemovedFine.Reserve(RemovedSections.Fine);
	OutDelta.AddedSimulation.Reserve(AddedSections.Simulation);
	OutDelta.RemovedSimulation.Reserve(RemovedSections.Simulation);
	for (const auto& Pair : Next.Exact)
	{
		const auto* Previous = PreviousInterest.Exact.Find(Pair.Key);
		if (!Previous) OutDelta.AddedExact.Add(Pair.Key);
		if (Pair.Value.bSimulation && (!Previous || !Previous->bSimulation)) OutDelta.AddedSimulation.Add(Pair.Key);
		if (Pair.Value.bFineRender && (!Previous || !Previous->bFineRender)) OutDelta.AddedFine.Add(Pair.Key);
	}
	for (const auto& Pair : PreviousInterest.Exact)
	{
		const auto* Desired = Next.Exact.Find(Pair.Key);
		if (!Desired) OutDelta.RemovedExact.Add(Pair.Key);
		if (Pair.Value.bSimulation && (!Desired || !Desired->bSimulation)) OutDelta.RemovedSimulation.Add(Pair.Key);
		if (Pair.Value.bFineRender && (!Desired || !Desired->bFineRender)) OutDelta.RemovedFine.Add(Pair.Key);
	}
	OutDelta.FineResidency.Added.Reserve(AddedShards);
	OutDelta.FineResidency.Removed.Reserve(RemovedShards);
	OutDelta.FineResidency.Retained.Reserve(RetainedShards);
	for (const auto& Pair : Next.FineShardDemands)
	{
		if (PreviousInterest.FineShardDemands.Contains(Pair.Key)) OutDelta.FineResidency.Retained.Add(Pair.Key);
		else OutDelta.FineResidency.Added.Add(Pair.Key);
	}
	for (const auto& Pair : PreviousInterest.FineShardDemands)
		if (!Next.FineShardDemands.Contains(Pair.Key)) OutDelta.FineResidency.Removed.Add(Pair.Key);
	OutDelta.AddedSurface.Reserve(Next.Surface.Num()); OutDelta.RemovedSurface.Reserve(PreviousInterest.Surface.Num());
	OutDelta.AddedMacro.Reserve(Next.Macro.Num()); OutDelta.RemovedMacro.Reserve(PreviousInterest.Macro.Num());
	OutDelta.ChangedGeometry.Reserve(Next.Geometry.Num());
	OutDelta.bFineResidencyChanged = bResidencyChanged;
	OutDelta.bPageLayoutChanged = bLayoutChanged;
	Difference(PreviousInterest.Surface, Next.Surface, OutDelta.AddedSurface, OutDelta.RemovedSurface);
	Difference(PreviousInterest.Macro, Next.Macro, OutDelta.AddedMacro, OutDelta.RemovedMacro);
	OutDelta.bVisualPartitionChanged = !OutDelta.AddedFine.IsEmpty() || !OutDelta.RemovedFine.IsEmpty() ||
		!OutDelta.AddedSurface.IsEmpty() || !OutDelta.RemovedSurface.IsEmpty() ||
		!OutDelta.AddedMacro.IsEmpty() || !OutDelta.RemovedMacro.IsEmpty() || bResidencyChanged || bLayoutChanged;
	for (const auto& Pair : Next.Geometry)
	{
		const auto* PreviousGeometry = PreviousInterest.Geometry.Find(Pair.Key);
		if (!PreviousGeometry || *PreviousGeometry != Pair.Value)
		{ OutDelta.ChangedGeometry.Add(Pair.Key); OutDelta.bVisualPartitionChanged = true; }
	}
	if (OutDelta.ResourceLease)
	{
		const uint64 Actual = OutDelta.GetAllocatedBytes();
		const uint64 Granted = OutDelta.ResourceLease->Bytes();
		if (Actual > Granted)
		{
			ConfigurationError = FString::Printf(TEXT("TerminalFailure: interest delta actual=%llu granted=%llu"), Actual, Granted);
			return false;
		}
		if (!OutDelta.ResourceLease->Resize(FMath::Max<uint64>(1, Actual)))
		{
			ConfigurationError = TEXT("TerminalFailure: interest delta settlement");
			return false;
		}
	}
	OutDelta.bVisualPartitionChanged |= !SameFinePagePlan(PreviousInterest.FinePagePlan, Next.FinePagePlan);
	if (!OutDelta.bVisualPartitionChanged && bCoarsePlanChanged && (!Next.Surface.IsEmpty() || !Next.Macro.IsEmpty()))
	{
		// Identical mesh keys may still own a different set of world XY cells.
		const auto HasChangedDisk = [](const FVoxelInterestSet& From, const FVoxelInterestSet& To)
		{
			for (const auto& Pair : From.Sources)
			{
				const auto* Other = To.Sources.Find(Pair.Key);
				for (int32 Stage = 0; Stage < VoxelStreamingGeometry::CoarseStageCount; ++Stage)
				{
					const auto Disk = VoxelCoarseFootprint::GetDisk(Pair.Value, Stage);
					if (Disk.Radius > 0 && (!Other || Disk != VoxelCoarseFootprint::GetDisk(*Other, Stage))) return true;
				}
			}
			return false;
		};
		OutDelta.bVisualPartitionChanged = HasChangedDisk(PreviousInterest, Next) || HasChangedDisk(Next, PreviousInterest);
	}
	bool bChanged = !OutDelta.AddedExact.IsEmpty() || !OutDelta.RemovedExact.IsEmpty() ||
		OutDelta.bVisualPartitionChanged || Next.Warmup.Num() != PreviousInterest.Warmup.Num() ||
		Next.Sources.Num() != PreviousInterest.Sources.Num() ||
		!SamePriorities(Next.SurfacePriorities, PreviousInterest.SurfacePriorities) ||
		!SamePriorities(Next.MacroPriorities, PreviousInterest.MacroPriorities);
	if (!bChanged)
	{
		for (const auto& Pair : Next.Sources)
		{
			const FVoxelSourceInterest* Previous = PreviousInterest.Sources.Find(Pair.Key);
			if (!Previous || !SameRuntimeSet(Pair.Value.DataSections, Previous->DataSections) ||
				!SameRuntimeSet(Pair.Value.CollisionSections, Previous->CollisionSections))
			{
				bChanged = true;
				break;
			}
		}
	}
	if (!bChanged)
	{
		for (const auto& Pair : Next.Warmup)
		{
			const FVoxelExactDemand* Previous = PreviousInterest.Warmup.Find(Pair.Key);
			if (!Previous || !SameDemandSemantics(*Previous, Pair.Value))
			{
				bChanged = true;
				break;
			}
		}
	}
	if (!bChanged)
	{
		for (const auto& Pair : Next.Exact)
		{
			const FVoxelExactDemand* Previous = PreviousInterest.Exact.Find(Pair.Key);
			if (!Previous || !SameDemandSemantics(*Previous, Pair.Value))
			{
				bChanged = true;
				break;
			}
		}
	}
	bool bDemandChanged = Next.Exact.Num() != PreviousInterest.Exact.Num() || Next.Warmup.Num() != PreviousInterest.Warmup.Num();
	bool bPriorityChanged = 					!SamePriorities(Next.SurfacePriorities, PreviousInterest.SurfacePriorities) ||
							!SamePriorities(Next.MacroPriorities, PreviousInterest.MacroPriorities);
	for (const auto& Pair : Next.Exact)
	{
		const auto* Previous = PreviousInterest.Exact.Find(Pair.Key);
		bDemandChanged |= !Previous || !SameDemandSemantics(*Previous, Pair.Value);
		bPriorityChanged |= !Previous || Previous->ServicePriority != Pair.Value.ServicePriority;
	}
	bPriorityChanged |= !SameRuntimeMap(Next.GeometryServicePriorities, PreviousInterest.GeometryServicePriorities) ||
		!SameRuntimeMap(Next.FinePageServicePriorities, PreviousInterest.FinePageServicePriorities);
	const auto NextRevision = [](const uint64 Revision, const bool bChanged)
	{
		check(!bChanged || Revision < MAX_uint64);
		return bChanged ? Revision + 1 : Revision;
	};
	Next.PublicationRevision = PublicationSerial = NextRevision(PublicationSerial, OutDelta.bVisualPartitionChanged || PublicationSerial == 0);
	Next.DemandRevision = DemandSerial = NextRevision(DemandSerial, bDemandChanged || DemandSerial == 0);
	Next.PriorityRevision = PrioritySerial = NextRevision(PrioritySerial, bPriorityChanged || PrioritySerial == 0);
	Next.ResidencyRevision = ResidencySerial = NextRevision(ResidencySerial, bResidencyChanged || ResidencySerial == 0);
	Next.LayoutRevision = LayoutSerial = NextRevision(LayoutSerial, bLayoutChanged || LayoutSerial == 0);
	OutDelta.bRuntimeDemandChanged = bDemandChanged;
	bChanged |= bDemandChanged || bResidencyChanged || bLayoutChanged;
	LatestSettings = InSettings;
	LatestCustomModelPaddingCells = CustomModelPaddingCells;
	bHasSettings = true;
	bCoarseRefreshDeferred = bPublishFineFirst;
	SourceRoot = CandidateRoot;
	if (CandidateLeases) FineLeases = MoveTemp(CandidateLeases);
	if (CandidateLayout) FineLayout = MoveTemp(CandidateLayout);
	OutInterest = MakeOutput(MoveTemp(Next));
	LatestInterest = OutInterest;
	if (LatestInterest && LatestInterest->CoarseCompositionLease) LatestInterest->CoarseCompositionLease->MarkPublished();
	bOutSnapshot = true;
	return bChanged;
}

void FVoxelInterestRuntime::Reset()
{
	SourceRoot.Reset();
	FineLeases.Reset();
	FineLayout.Reset();
	CoarsePlanner.Reset();
	LastPlanningError.Reset();
	LatestInterest = {};
	LatestSettings = {};
	FineDemandSequence = 0;
	bHasSettings = false;
	bCoarseRefreshDeferred = false;
}
