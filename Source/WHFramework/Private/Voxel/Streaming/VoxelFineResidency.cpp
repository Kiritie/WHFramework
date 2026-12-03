#include "Voxel/Streaming/VoxelFineResidency.h"

#include "Voxel/Generation/VoxelGenerationAllocation.h"

void FVoxelFineResidency::BindResources(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer)
{
	Resources = InResources;
	Consumer = InConsumer;
}

TSharedPtr<const FVoxelFineResidency, ESPMode::ThreadSafe> FVoxelFineResidency::Capture(FString& OutError) const
{
	if (!Resources) return MakeShared<FVoxelFineResidency, ESPMode::ThreadSafe>(*this);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineResidency>(), Lease))
	{
		OutError = TEXT("CapacityBlocked: Fine residency snapshot");
		return nullptr;
	}
	return VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineResidency>(Lease, *this);
}

bool FVoxelFineResidency::Initialize(const FGuid& InSource, const FVoxelFineWindowSettings& InSettings,
	const FIntVector& InPosition, const int32 InGuardRadiusCells, const int32 InWorldMinZ, const int32 InWorldMaxZ, FString& OutError)
{
	if (!InSource.IsValid())
	{
		OutError = TEXT("Fine Source 身份不合法");
		return false;
	}
	if (!InSettings.Validate(InGuardRadiusCells, OutError))
	{
		return false;
	}
	FVoxelFineResidency Candidate;
	Candidate.Resources = Resources;
	Candidate.Consumer = Consumer;
	Candidate.Source = InSource;
	Candidate.Settings = InSettings;
	Candidate.GuardRadiusCells = InGuardRadiusCells;
	Candidate.WorldMinZ = InWorldMinZ;
	Candidate.WorldMaxZ = InWorldMaxZ;
	Candidate.NextWindowSerial = NextWindowSerial + 1;
	FVoxelFineWindow NewWindow;
	FVoxelFineSpatialCapacity WindowCapacity{Resources, Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineWindow>()};
	if (Candidate.NextWindowSerial == 0 ||
		!FVoxelFineSpatial::BuildWindow(InPosition, InSettings, InWorldMinZ, InWorldMaxZ,
			Candidate.NextWindowSerial, NewWindow, OutError, &WindowCapacity))
	{
		return false;
	}
	Candidate.Current = WindowCapacity.Lease ? VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineWindow>(WindowCapacity.Lease, MoveTemp(NewWindow)) :
		MakeShared<FVoxelFineWindow, ESPMode::ThreadSafe>(MoveTemp(NewWindow));
	FVoxelFineMovementDelta Movement;
	if (!Candidate.UpdateMovement(InPosition, FVector::ZeroVector, 0.0, Movement, OutError, false))
	{
		return false;
	}
	Candidate.ResidencyRevision = ResidencyRevision + 1;
	*this = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

bool FVoxelFineResidency::UpdateMovement(const FIntVector& InPosition, const FVector& InVelocityCellsPerSecond,
	const double InPredictionSeconds, FVoxelFineMovementDelta& OutDelta, FString& OutError, const bool bInProduceDelta)
{
	if (GetCurrent().Serial == 0 || InVelocityCellsPerSecond.ContainsNaN() ||
		!FMath::IsFinite(InPredictionSeconds) || InPredictionSeconds < 0.0)
	{
		OutError = TEXT("Fine 移动输入不合法或尚未初始化");
		return false;
	}
	FIntVector NewGuardStart;
	if (!FVoxelFineSpatial::TrySnap(InPosition, VoxelBlock::Size, NewGuardStart))
	{
		OutError = TEXT("Fine Guard 起点越界");
		return false;
	}
	NewGuardStart += FIntVector(VoxelBlock::Size / 2);
	const FVector Predicted = FVector(InPosition) + InVelocityCellsPerSecond * InPredictionSeconds;
	if (Predicted.GetMin() < MIN_int32 + 32.0 || Predicted.GetMax() > MAX_int32 - 32.0)
	{
		OutError = TEXT("预测位置越界");
		return false;
	}
	FIntVector NewGuardEnd;
	if (!FVoxelFineSpatial::TrySnap(FIntVector(FMath::FloorToInt(Predicted.X), FMath::FloorToInt(Predicted.Y),
		FMath::FloorToInt(Predicted.Z)), VoxelBlock::Size, NewGuardEnd))
	{
		OutError = TEXT("预测 Guard Anchor 越界");
		return false;
	}
	NewGuardEnd += FIntVector(VoxelBlock::Size / 2);
	FVoxelFineMovementDelta Candidate;
	Candidate.bGuardChanged = !GuardStartAnchor.IsSet() || GuardStartAnchor.GetValue() != NewGuardStart ||
		!GuardEndAnchor.IsSet() || GuardEndAnchor.GetValue() != NewGuardEnd;
	Candidate.bPriorityChanged = LastPosition != InPosition || LastVelocity != InVelocityCellsPerSecond;
	if (Candidate.bGuardChanged)
	{
		TSet<FIntVector> NewGuard;
		FVoxelFineSpatialCapacity GuardCapacity{Resources, Consumer, EVoxelTerrainResourcePool::Input,
			VoxelBoundedAllocation::WorkerSharedBytes<TSet<FIntVector>>()};
		if (!FVoxelFineSpatial::GatherSweptGuard(FVector(NewGuardStart), FVector(NewGuardEnd), GuardRadiusCells + 14,
			WorldMinZ, WorldMaxZ, 262144, NewGuard, OutError, &GuardCapacity))
		{
			return false;
		}
		if (bInProduceDelta && !TVoxelFineSetDelta<FIntVector>::TryCalculate(GetGuard(), NewGuard,
			Candidate.Collision, OutError, Resources, Consumer))
		{
			return false;
		}
		Guard = GuardCapacity.Lease ? VoxelBoundedAllocation::MakeWorkerShared<TSet<FIntVector>>(GuardCapacity.Lease, MoveTemp(NewGuard)) :
			MakeShared<TSet<FIntVector>, ESPMode::ThreadSafe>(MoveTemp(NewGuard));
		GuardStartAnchor = NewGuardStart;
		GuardEndAnchor = NewGuardEnd;
		++RuntimeDemandRevision;
	}
	if (Candidate.bPriorityChanged || PriorityRevision == 0)
	{
		++PriorityRevision;
	}
	LastPosition = InPosition;
	LastVelocity = InVelocityCellsPerSecond;
	LastPredictionSeconds = InPredictionSeconds;
	OutDelta = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

namespace
{
	constexpr int32 MaximumSafetySections = 262144;
	// 两端均为体素坐标，扩张区段后与线段相交即为保护路径实际经过的区段。
	struct FFineMovementSweep
	{
		FVector Start;
		FVector End;
		double Extent = 0.0;
		FVoxelGenerationBounds Sections;
		int32 MaximumRows = 0;

		bool Initialize(const FVector& InStart, const FVector& InEnd, const int32 InRadius,
			const int32 InMinZ, const int32 InMaxZ, FString& OutError)
		{
			Start = InStart;
			End = InEnd;
			Extent = InRadius + 14;
			int64 Rows = 1;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				double Min = FMath::Min(Start[Axis], End[Axis]) - Extent;
				double Max = FMath::Max(Start[Axis], End[Axis]) + Extent + 1.0;
				if (Axis == 2)
				{
					Min = FMath::Max(Min, double(InMinZ));
					Max = FMath::Min(Max, double(InMaxZ));
				}
				if (!FMath::IsFinite(Min) || !FMath::IsFinite(Max) || Min < MIN_int32 + VoxelBlock::Size ||
					Max > MAX_int32 - VoxelBlock::Size || Min >= Max)
				{
					OutError = TEXT("Fine movement sweep exceeds world bounds");
					return false;
				}
				Sections.Min[Axis] = int32(FVoxelFineSpatial::FloorDivide(FMath::FloorToInt64(Min), VoxelBlock::Size));
				Sections.Max[Axis] = 1 + int32(FVoxelFineSpatial::FloorDivide(FMath::CeilToInt64(Max) - 1, VoxelBlock::Size));
				const int64 Span = int64(Sections.Max[Axis]) - Sections.Min[Axis];
				if (Span > MaximumSafetySections / Rows)
				{
					OutError = TEXT("SafetyRangeTooLarge: Fine movement sweep");
					return false;
				}
				Rows *= Span;
			}
			MaximumRows = int32(Rows);
			return true;
		}

		bool FindEntry(const FIntVector& Section, double& OutEntry) const
		{
			if (!Sections.Contains(Section)) return false;
			const FVector Corner = FVector(Section) * VoxelBlock::Size;
			double Enter = 0.0;
			double Exit = 1.0;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				const double Low = Corner[Axis] - Extent - 1.0;
				const double High = Corner[Axis] + VoxelBlock::Size + Extent;
				const double Delta = End[Axis] - Start[Axis];
				if (Delta == 0.0)
				{
					if (Start[Axis] < Low || Start[Axis] > High) return false;
					continue;
				}
				const double A = (Low - Start[Axis]) / Delta;
				const double B = (High - Start[Axis]) / Delta;
				Enter = FMath::Max(Enter, FMath::Min(A, B));
				Exit = FMath::Min(Exit, FMath::Max(A, B));
				if (Enter > Exit) return false;
			}
			OutEntry = Enter;
			return true;
		}

		template<typename F>
		bool VisitWhile(F&& Visitor) const
		{
			for (int32 Z = Sections.Min.Z; Z < Sections.Max.Z; ++Z)
				for (int32 Y = Sections.Min.Y; Y < Sections.Max.Y; ++Y)
					for (int32 X = Sections.Min.X; X < Sections.Max.X; ++X)
					{
						const FIntVector Section(X, Y, Z);
						double Entry;
						if (FindEntry(Section, Entry) && !Visitor(Section, Entry)) return false;
					}
			return true;
		}

		template<typename F>
		void Visit(F&& Visitor) const
		{
			VisitWhile([&](const FIntVector& Key, const double Entry) { Visitor(Key, Entry); return true; });
		}
	};

	bool BeforeSection(const FIntVector& A, const FIntVector& B)
	{
		if (A.X != B.X) return A.X < B.X;
		if (A.Y != B.Y) return A.Y < B.Y;
		return A.Z < B.Z;
	}

	FVoxelFineShardKey SectionShard(const FIntVector& Section, const int32 Side)
	{
		const int32 SectionsPerShard = Side / VoxelBlock::Size;
		return {FIntVector(int32(FVoxelFineSpatial::FloorDivide(Section.X, SectionsPerShard)),
			int32(FVoxelFineSpatial::FloorDivide(Section.Y, SectionsPerShard)),
			int32(FVoxelFineSpatial::FloorDivide(Section.Z, SectionsPerShard))) * Side, Side};
	}

	FVoxelGenerationBounds SectionCellBounds(const FVoxelGenerationBounds& Sections)
	{
		return {Sections.Min * VoxelBlock::Size, Sections.Max * VoxelBlock::Size};
	}

	EVoxelFineReceiptMissing MissingReceipts(const FVoxelFineSectionCoverage& Evidence, const FVoxelFineSafetyContext& Context)
	{
		EVoxelFineReceiptMissing Missing = EVoxelFineReceiptMissing::None;
		if (Evidence.WorldEpoch != Context.WorldEpoch) Missing |= EVoxelFineReceiptMissing::World;
		if (Evidence.CoverageRootSerial != Context.CoverageRootSerial) Missing |= EVoxelFineReceiptMissing::Snapshot;
		if (!Evidence.bWholeVisualCommitted) Missing |= EVoxelFineReceiptMissing::Visual;
		if (!Evidence.bWholeCollisionCommitted) Missing |= EVoxelFineReceiptMissing::Collision;
		if (Evidence.bWholeVisualCommitted && !Evidence.bContentVersionsCurrent) Missing |= EVoxelFineReceiptMissing::Content;
		return Missing;
	}
}

const TCHAR* FVoxelFineHandoffBlock::GetStageName() const
{
	switch (Stage)
	{
	case EVoxelFineSafetyStage::History: return TEXT("history");
	case EVoxelFineSafetyStage::Connection: return TEXT("connection");
	case EVoxelFineSafetyStage::Guard: return TEXT("guard");
	case EVoxelFineSafetyStage::Forecast: return TEXT("forecast");
	case EVoxelFineSafetyStage::Window: return TEXT("window");
	default: return TEXT("ready");
	}
}

FString FVoxelFineHandoffBlock::DescribeMissing() const
{
	FString Result;
	const auto Add = [&](const EVoxelFineReceiptMissing Flag, const TCHAR* Name)
	{
		if (EnumHasAnyFlags(Missing, Flag))
		{
			if (!Result.IsEmpty()) Result += TEXT("|");
			Result += Name;
		}
	};
	Add(EVoxelFineReceiptMissing::World, TEXT("worldEpoch"));
	Add(EVoxelFineReceiptMissing::Snapshot, TEXT("snapshot"));
	Add(EVoxelFineReceiptMissing::Visual, TEXT("finePresentation"));
	Add(EVoxelFineReceiptMissing::Collision, TEXT("collisionReceipt"));
	Add(EVoxelFineReceiptMissing::Content, TEXT("contentVersion"));
	Add(EVoxelFineReceiptMissing::Window, TEXT("outsideCandidate"));
	return Result;
}

bool FVoxelFineResidency::EvaluateSafety(const FVoxelFineSafetyContext& InSafetyContext,
	TFunctionRef<FVoxelFineSectionCoverage(const FIntVector&)> InCommittedCoverage,
	FVoxelFineSafetyResult& OutSafety, FString& OutError, const bool bInCollectMissing, const bool bInTrackProgress) const
{
	OutSafety = {};
	if (!GetCurrent().Serial || !InSafetyContext.WorldEpoch || !InSafetyContext.CoverageRootSerial ||
		!FMath::IsFinite(InSafetyContext.PredictionSeconds) || InSafetyContext.PredictionSeconds != LastPredictionSeconds)
	{
		OutError = TEXT("Fine safety snapshot or movement prediction is stale");
		return false;
	}
	const FVector Prev(InSafetyContext.LastAcceptedPosition), Now(LastPosition);
	const FVector Future = Now + LastVelocity * LastPredictionSeconds;
	FFineMovementSweep History, Forecast;
	if (!History.Initialize(Prev, Now, GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError) ||
		!Forecast.Initialize(Now, Future, GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError)) return false;
	FVoxelFineSafetyResult Result;
	Result.CoverageRootSerial = InSafetyContext.CoverageRootSerial;
	Result.SweptSections = {History.Sections.Min.ComponentMin(Forecast.Sections.Min), History.Sections.Max.ComponentMax(Forecast.Sections.Max)};
	Result.ForecastSections = Forecast.Sections;
	Result.Movement.From = InSafetyContext.LastAcceptedPosition;
	Result.Movement.Confirmed = LastPosition;
	Result.Movement.ProofBounds = SectionCellBounds(Result.SweptSections);
	Result.Movement.bValid = true;
	Result.Movement.WorldEpoch = InSafetyContext.WorldEpoch;
	Result.Movement.CoverageRoot = InSafetyContext.CoverageRootSerial;
	const auto IsCovered = [&](const FIntVector& Key)
	{
		return MissingReceipts(InCommittedCoverage(Key), InSafetyContext) == EVoxelFineReceiptMissing::None;
	};
	if (!bInTrackProgress && !bInCollectMissing)
	{
		Result.bWholeGuardCovered = true;
		for (const FIntVector& Key : GetGuard())
		{
			if (!IsCovered(Key)) { Result.bWholeGuardCovered = false; break; }
		}
		const auto Visit = [&](const FIntVector& Key, double)
		{
			return (Result.bWholeGuardCovered && GetGuard().Contains(Key)) || IsCovered(Key);
		};
		Result.bHistoryCovered = History.VisitWhile(Visit);
		Result.bConnectionCovered = true;
		if (MovementCorridor)
		{
			for (const FIntVector& Key : *MovementCorridor)
			{
				if (!IsCovered(Key)) { Result.bConnectionCovered = false; break; }
			}
		}
		Result.bWholeSweepCovered = Result.bHistoryCovered && Result.bConnectionCovered && Forecast.VisitWhile(Visit);
		OutSafety = MoveTemp(Result);
		OutError.Reset();
		return true;
	}
	if (bInCollectMissing)
	{
		const int64 Rows = int64(GetGuard().Num()) + History.MaximumRows + Forecast.MaximumRows +
			(MovementCorridor ? MovementCorridor->Num() : 0);
		if (Rows > MAX_int32) { OutError = TEXT("Oversized: Fine safety rows"); return false; }
		FVoxelFineSpatialCapacity Capacity{Resources, Consumer, EVoxelTerrainResourcePool::Input};
		if (!Capacity.GrantSet<FIntVector>(int32(Rows), OutError)) return false;
		Result.MissingSections.Reserve(int32(Rows));
		Result.ResourceLease = MoveTemp(Capacity.Lease);
	}
	double FirstBlockDistance = MAX_dbl;
	// 历史和连接分别按扫入位置及离确认点的距离排序，向已有调度队列一次提供一批缺失区段。
	struct FHandoffCandidate
	{
		FIntVector Key;
		EVoxelFineSafetyStage Stage;
		double Distance;
	};
	constexpr int32 MaximumHandoffDemands = FVoxelFineMovementReceipt::MaximumHandoffDemands;
	TArray<FHandoffCandidate, TFixedAllocator<MaximumHandoffDemands>> Candidates;
	const auto Precedes = [](const FHandoffCandidate& A, const FHandoffCandidate& B)
	{
		if (A.Stage != B.Stage) return A.Stage < B.Stage;
		if (A.Distance != B.Distance) return A.Distance < B.Distance;
		return BeforeSection(A.Key, B.Key);
	};
	const auto Inspect = [&](const FIntVector& Key, const EVoxelFineSafetyStage Stage, const double Distance)
	{
		const auto Missing = MissingReceipts(InCommittedCoverage(Key), InSafetyContext);
		if (Missing == EVoxelFineReceiptMissing::None) return true;
		if (bInCollectMissing) Result.MissingSections.Add(Key);
		if (bInTrackProgress && (Stage == EVoxelFineSafetyStage::History || Stage == EVoxelFineSafetyStage::Connection))
		{
			const FHandoffCandidate Candidate{Key, Stage, Distance};
			if (Candidates.Num() < MaximumHandoffDemands || Precedes(Candidate, Candidates.Last()))
			{
				if (Candidates.Num() == MaximumHandoffDemands) Candidates.Pop(EAllowShrinking::No);
				int32 Index = Candidates.Num();
				while (Index > 0 && Precedes(Candidate, Candidates[Index - 1])) --Index;
				Candidates.Insert(Candidate, Index);
			}
		}
		auto& Block = Result.Movement.FirstBlock;
		if (Block.Stage == EVoxelFineSafetyStage::None || Stage < Block.Stage ||
			(Stage == Block.Stage && (Distance < FirstBlockDistance || (Distance == FirstBlockDistance && BeforeSection(Key, Block.Section)))))
		{
			Block = {Stage, Key, Missing};
			FirstBlockDistance = Distance;
		}
		return false;
	};

	double ConfirmedUntil = 1.0;
	Result.bHistoryCovered = true;
	Result.bConnectionCovered = true;
	History.Visit([&](const FIntVector& Key, const double Entry)
	{
		if (!Inspect(Key, EVoxelFineSafetyStage::History, Entry))
		{
			Result.bHistoryCovered = false;
			if (MovementCorridor && MovementCorridor->Contains(Key)) Result.bConnectionCovered = false;
			ConfirmedUntil = FMath::Min(ConfirmedUntil, Entry);
		}
	});
	if (!Result.bHistoryCovered)
	{
		Result.Movement.Confirmed = Result.Movement.From;
		const double Length = (Now - Prev).GetAbsMax();
		if (Length > 0.0 && ConfirmedUntil * Length > 1.0)
		{
			// 在首个缺回执的格子前截断，对取整后的实际线段再次验证。
			const FVector Candidate = Prev + (Now - Prev) * (ConfirmedUntil - 1.0 / Length);
			const FIntVector Cell(FMath::RoundToInt(Candidate.X), FMath::RoundToInt(Candidate.Y), FMath::RoundToInt(Candidate.Z));
			FFineMovementSweep Prefix;
			if (!Prefix.Initialize(Prev, FVector(Cell), GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError)) return false;
			const bool bAll = Prefix.VisitWhile([&](const FIntVector& Key, double)
			{
				return IsCovered(Key);
			});
			if (bAll) Result.Movement.Confirmed = Cell;
		}
	}
	if (MovementCorridor)
	{
		for (const FIntVector& Key : *MovementCorridor)
		{
			const FVector Center = (FVector(Key) + FVector(0.5)) * VoxelBlock::Size;
			Result.Movement.ProofBounds.Min = Result.Movement.ProofBounds.Min.ComponentMin(Key * VoxelBlock::Size);
			Result.Movement.ProofBounds.Max = Result.Movement.ProofBounds.Max.ComponentMax((Key + FIntVector(1)) * VoxelBlock::Size);
			double Entry;
			if (History.FindEntry(Key, Entry)) continue;
			Result.bConnectionCovered &= Inspect(Key, EVoxelFineSafetyStage::Connection, FVector::DistSquared(Center, Prev));
		}
	}
	Result.bWholeGuardCovered = true;
	for (const FIntVector& Key : GetGuard())
	{
		Result.Movement.ProofBounds.Min = Result.Movement.ProofBounds.Min.ComponentMin(Key * VoxelBlock::Size);
		Result.Movement.ProofBounds.Max = Result.Movement.ProofBounds.Max.ComponentMax((Key + FIntVector(1)) * VoxelBlock::Size);
		double Entry;
		if (Result.bHistoryCovered && History.FindEntry(Key, Entry)) continue;
		const FVector Center = (FVector(Key) + FVector(0.5)) * VoxelBlock::Size;
		Result.bWholeGuardCovered &= Inspect(Key, EVoxelFineSafetyStage::Guard, FVector::DistSquared(Center, Now));
	}
	bool bForecastCovered = true;
	Forecast.Visit([&](const FIntVector& Key, const double Entry)
	{
		if (Result.bWholeGuardCovered && GetGuard().Contains(Key)) return;
		double HistoricalEntry;
		if (Result.bHistoryCovered && History.FindEntry(Key, HistoricalEntry)) return;
		bForecastCovered &= Inspect(Key, EVoxelFineSafetyStage::Forecast, Entry);
	});
	Result.bWholeSweepCovered = Result.bHistoryCovered && Result.bConnectionCovered && bForecastCovered;
	for (const FHandoffCandidate& Candidate : Candidates) Result.Movement.HandoffDemands.Add(Candidate.Key);
	OutSafety = MoveTemp(Result);
	OutError.Reset();
	return true;
}

bool FVoxelFineResidency::BuildResidents(const FVoxelFineWindow* InPending, const TSet<FIntVector>* InCorridor,
	TSharedPtr<const TSet<FVoxelFineShardKey>, ESPMode::ThreadSafe>& OutResidents, FString& OutError) const
{
	if (!InPending && (!InCorridor || InCorridor->IsEmpty()))
	{
		OutResidents.Reset();
		return true;
	}
	const int64 Rows = int64(GetCurrent().Shards.Num()) + (InPending ? InPending->Shards.Num() : 0) +
		(InCorridor ? InCorridor->Num() : 0);
	if (Rows > MAX_int32) { OutError = TEXT("Oversized: Fine resident union"); return false; }
	FVoxelFineSpatialCapacity Capacity{Resources, Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<TSet<FVoxelFineShardKey>>()};
	if (!Capacity.GrantSet<FVoxelFineShardKey>(int32(Rows), OutError)) return false;
	TSet<FVoxelFineShardKey> Combined;
	Combined.Reserve(int32(Rows));
	Combined.Append(GetCurrent().Shards);
	if (InPending) Combined.Append(InPending->Shards);
	if (InCorridor)
	{
		for (const FIntVector& Section : *InCorridor) Combined.Add(SectionShard(Section, Settings.PreferredShardSideCells));
	}
	OutResidents = Capacity.Lease ? VoxelBoundedAllocation::MakeWorkerShared<TSet<FVoxelFineShardKey>>(Capacity.Lease, MoveTemp(Combined)) :
		MakeShared<TSet<FVoxelFineShardKey>, ESPMode::ThreadSafe>(MoveTemp(Combined));
	return true;
}

bool FVoxelFineResidency::TrackMovementCorridor(const FIntVector& InPrevious, const FIntVector& InAccepted, FString& OutError)
{
	FFineMovementSweep Observed, Unconfirmed;
	if (!Observed.Initialize(FVector(InPrevious), FVector(LastPosition), GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError) ||
		!Unconfirmed.Initialize(FVector(InAccepted), FVector(LastPosition), GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError)) return false;
	const auto& CurrentWindow = GetCurrent();
	const bool bVisitObserved = !FVoxelFineSpatial::ContainsBounds(CurrentWindow.Bounds, SectionCellBounds(Observed.Sections));
	const bool bVisitUnconfirmed = InPrevious != InAccepted &&
		!FVoxelFineSpatial::ContainsBounds(CurrentWindow.Bounds, SectionCellBounds(Unconfirmed.Sections));
	if (!bVisitObserved && !bVisitUnconfirmed) return true;
	const auto Visit = [&](auto&& Function)
	{
		if (bVisitObserved) Observed.Visit(Function);
		if (bVisitUnconfirmed) Unconfirmed.Visit(Function);
	};
	const auto NeedsAdding = [&](const FIntVector& Section)
	{
		return !CurrentWindow.Shards.Contains(SectionShard(Section, Settings.PreferredShardSideCells)) &&
			(!MovementCorridor || !MovementCorridor->Contains(Section));
	};
	bool bNew = false;
	bool bNewDemand = false;
	Visit([&](const FIntVector& Section, double)
	{
		if (!NeedsAdding(Section)) return;
		bNew = true;
		bNewDemand |= !GetResidentShards().Contains(SectionShard(Section, Settings.PreferredShardSideCells));
	});
	if (!bNew) return true;
	const int64 Rows = (MovementCorridor ? int64(MovementCorridor->Num()) : 0) +
		(bVisitObserved ? Observed.MaximumRows : 0) + (bVisitUnconfirmed ? Unconfirmed.MaximumRows : 0);
	if (Rows > MAX_int32) { OutError = TEXT("Oversized: Fine movement corridor"); return false; }
	FVoxelFineSpatialCapacity Capacity{Resources, Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<TSet<FIntVector>>()};
	if (!Capacity.GrantSet<FIntVector>(int32(Rows), OutError)) return false;
	TSet<FIntVector> Sections;
	Sections.Reserve(int32(Rows));
	if (MovementCorridor) Sections.Append(*MovementCorridor);
	Visit([&](const FIntVector& Key, double) { if (NeedsAdding(Key)) Sections.Add(Key); });
	if (Sections.Num() > MaximumSafetySections) { OutError = TEXT("SafetyRangeTooLarge: Fine movement corridor"); return false; }
	TSharedPtr<const TSet<FIntVector>, ESPMode::ThreadSafe> NewCorridor = Capacity.Lease ?
		VoxelBoundedAllocation::MakeWorkerShared<TSet<FIntVector>>(Capacity.Lease, MoveTemp(Sections)) :
		MakeShared<TSet<FIntVector>, ESPMode::ThreadSafe>(MoveTemp(Sections));
	if (bNewDemand)
	{
		if (!BuildResidents(GetPending().IsSet() ? &GetPending().GetValue() : nullptr, NewCorridor.Get(), Residents, OutError)) return false;
		++ResidencyRevision;
	}
	MovementCorridor = MoveTemp(NewCorridor);
	++RuntimeDemandRevision;
	return true;
}

void FVoxelFineResidency::ReleaseVerifiedReturn(const FVoxelFineSafetyResult& InSafety)
{
	if (!MovementCorridor || GetPending().IsSet() || !InSafety.bHistoryCovered || !InSafety.bConnectionCovered) return;
	const auto& Window = GetCurrent().Bounds;
	if (!FVoxelFineSpatial::ContainsBounds(Window, SectionCellBounds(InSafety.ForecastSections))) return;
	for (const FIntVector& Key : GetGuard())
		if (!FVoxelFineSpatial::ContainsBounds(Window, SectionCellBounds({Key, Key + FIntVector(1)}))) return;
	MovementCorridor.Reset();
	Residents.Reset();
	++ResidencyRevision;
}

bool FVoxelFineResidency::PrepareMigration(const FIntVector& InPosition, const FVector& InVelocityCellsPerSecond,
	const double InMeasuredPreparationSeconds, const FVoxelFineSafetyContext& InSafetyContext,
	TFunctionRef<FVoxelFineSectionCoverage(const FIntVector&)> InCommittedCoverage,
	FVoxelFineMigrationDecision& OutDecision, FString& OutError)
{
	FVoxelFineSafetyResult Safety;
	if (!EvaluateSafety(InSafetyContext, InCommittedCoverage, Safety, OutError) ||
		!PrepareWindow(InPosition, InVelocityCellsPerSecond, InMeasuredPreparationSeconds, OutDecision, OutError))
	{
		return false;
	}
	OutDecision.Safety = MoveTemp(Safety);
	OutDecision.bRequiresTravelBarrier = !OutDecision.Safety.IsSafe();
	return true;
}

bool FVoxelFineResidency::PrepareWindow(const FIntVector& InPosition, const FVector& InVelocityCellsPerSecond,
	const double InMeasuredPreparationSeconds, FVoxelFineMigrationDecision& OutDecision, FString& OutError, const bool bInProduceDelta)
{
	OutDecision = {};
	OutDecision.bRequiresTravelBarrier = true;
	if (LastPosition != InPosition || LastVelocity != InVelocityCellsPerSecond)
	{
		OutError = TEXT("必须先为同一移动提案更新碰撞保护范围");
		return false;
	}
	if (GetCurrent().Serial == 0 || InVelocityCellsPerSecond.ContainsNaN() || !FMath::IsFinite(InMeasuredPreparationSeconds))
	{
		OutError = TEXT("Fine Window 尚未初始化或准备时间无效");
		return false;
	}
	FVoxelFineMigrationDecision Decision;
	Decision.bRequiresTravelBarrier = true;
	const double Preparation = FMath::Clamp(InMeasuredPreparationSeconds,
		Settings.MinimumPreparationSeconds, Settings.MaximumPreparationSeconds);
	const double Margin = GuardRadiusCells + 14 + Settings.GuardMarginCells;
	Decision.RequiredMarginCells = Margin +
		FMath::Max(FMath::Abs(InVelocityCellsPerSecond.X), FMath::Abs(InVelocityCellsPerSecond.Y)) * Preparation;
	const FVoxelFineWindow* Existing = GetPending().IsSet() ? &GetPending().GetValue() : nullptr;
	FIntVector GuardMin(MAX_int32), GuardMax(MIN_int32);
	for (const FIntVector& Key : GetGuard())
	{
		GuardMin = GuardMin.ComponentMin(Key * VoxelBlock::Size);
		GuardMax = GuardMax.ComponentMax((Key + FIntVector(1)) * VoxelBlock::Size);
	}
	FFineMovementSweep Forecast;
	const FVector Now(InPosition);
	if (!Forecast.Initialize(Now, Now + InVelocityCellsPerSecond * LastPredictionSeconds, GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError)) return false;
	const auto ForecastCells = SectionCellBounds(Forecast.Sections);
	GuardMin = GuardMin.ComponentMin(ForecastCells.Min);
	GuardMax = GuardMax.ComponentMax(ForecastCells.Max);
	// The preparation front can advance while the committed window still protects the player.
	// Keep the guard inside the trailing edge of the next window before changing that front.
	const FVoxelFineWindow& Target = Existing ? *Existing : GetCurrent();
	FIntVector NewAnchor = Target.Anchor;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const double Travel = InVelocityCellsPerSecond[Axis] * Preparation;
		const double Position = InPosition[Axis];
		const bool bCanExtendNegative = Axis != 2 || Target.Bounds.Min.Z > WorldMinZ;
		const bool bCanExtendPositive = Axis != 2 || Target.Bounds.Max.Z < WorldMaxZ;
		const double NegativeRemaining = Position - Target.Bounds.Min[Axis];
		const double PositiveRemaining = Target.Bounds.Max[Axis] - Position;
		const bool bGuardExitsNegative = bCanExtendNegative && GuardMin[Axis] < Target.Bounds.Min[Axis];
		const bool bGuardExitsPositive = bCanExtendPositive && GuardMax[Axis] > Target.Bounds.Max[Axis];
		const bool bNearNegative = bCanExtendNegative &&
			(bGuardExitsNegative || NegativeRemaining <= Margin + FMath::Max(0.0, -Travel));
		const bool bNearPositive = bCanExtendPositive &&
			(bGuardExitsPositive || PositiveRemaining <= Margin + FMath::Max(0.0, Travel));
		if (!bNearNegative && !bNearPositive)
		{
			continue;
		}
		int32 Direction = 0;
		if (bGuardExitsNegative != bGuardExitsPositive)
		{
			Direction = bGuardExitsNegative ? -1 : 1;
		}
		else if (bNearNegative && bNearPositive)
		{
			Direction = InVelocityCellsPerSecond[Axis] < 0.0 ? -1 : InVelocityCellsPerSecond[Axis] > 0.0 ? 1 :
				(NegativeRemaining < PositiveRemaining ? -1 : 1);
		}
		else
		{
			Direction = bNearNegative ? -1 : 1;
		}
		const bool bGuardExits = Direction < 0 ? bGuardExitsNegative : bGuardExitsPositive;
		if (!bGuardExits && (Travel * Direction < 0.0 || (Existing && Travel == 0.0)))
		{
			continue;
		}
		const int64 Step = Axis == 2 ? Settings.VerticalShiftStepCells : Settings.ShiftStepCells;
		const int64 CurrentAnchor = GetCurrent().Anchor[Axis];
		const int64 Radius = Axis == 2 ? Settings.VerticalHalfExtentCells : Settings.RadiusCells;
		// A turn that has outgrown the pending window starts from the committed window on that axis.
		const int64 Start = bGuardExits && (int64(Target.Anchor[Axis]) - CurrentAnchor) * Direction < 0 ?
			CurrentAnchor : Target.Anchor[Axis];
		const int64 GuardEdge = Direction > 0 ? GuardMax[Axis] : GuardMin[Axis];
		const int64 Deficit = bGuardExits ? (GuardEdge - Start) * Direction - Radius : 0;
		// 直接定位下一次可服务的窗口，错过多个步长时不逐个提交中间窗口。
		const int64 Projected = int64(InPosition[Axis]) + FMath::RoundToInt64(Travel);
		const int64 RequestedDistance = FMath::Max(Deficit, (Projected - Start) * Direction);
		const int64 TrailingLimit = Direction > 0 ? int64(GuardMin[Axis]) + Radius - Start :
			Start - (int64(GuardMax[Axis]) - Radius);
		const int64 Steps = FMath::Min(FMath::Max<int64>(1, FMath::DivideAndRoundUp(FMath::Max<int64>(0, RequestedDistance), Step)),
			FMath::Max<int64>(0, TrailingLimit / Step));
		if (Steps == 0) continue;
		const int64 Coordinate = Start + Direction * Steps * Step;
		if (Coordinate < MIN_int32 || Coordinate > MAX_int32)
		{
			OutError = TEXT("Pending Anchor 越界");
			return false;
		}
		if (Existing)
		{
			const int64 Minimum = Axis == 2 ? FMath::Max<int64>(WorldMinZ, Coordinate - Radius) : Coordinate - Radius;
			const int64 Maximum = Axis == 2 ? FMath::Min<int64>(WorldMaxZ, Coordinate + Radius) : Coordinate + Radius;
			if (Direction > 0 ? Minimum > GuardMin[Axis] : Maximum < GuardMax[Axis]) continue;
		}
		NewAnchor[Axis] = int32(Coordinate);
	}
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const auto& Served = GetCurrent();
		if ((double(NewAnchor[Axis]) - Served.Anchor[Axis]) * InVelocityCellsPerSecond[Axis] < 0.0 &&
			GuardMin[Axis] >= Served.Bounds.Min[Axis] && GuardMax[Axis] <= Served.Bounds.Max[Axis])
			NewAnchor[Axis] = Served.Anchor[Axis];
	}
	if (NewAnchor == GetCurrent().Anchor)
	{
		if (Existing && !TryAbandonPending(Decision.Residency, OutError, bInProduceDelta)) return false;
		OutDecision = MoveTemp(Decision);
		OutError.Reset();
		return true;
	}
	if (Existing && Existing->Anchor == NewAnchor)
	{
		OutDecision = MoveTemp(Decision);
		OutError.Reset();
		return true;
	}
	FVoxelFineWindow NewWindow;
	FVoxelFineSpatialCapacity WindowCapacity{Resources, Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<TOptional<FVoxelFineWindow>>()};
	const uint64 Serial = NextWindowSerial + 1;
	if (Serial == 0 || !FVoxelFineSpatial::BuildWindow(NewAnchor, Settings, WorldMinZ, WorldMaxZ, Serial, NewWindow, OutError, &WindowCapacity))
	{
		return false;
	}
	TSharedPtr<const TSet<FVoxelFineShardKey>, ESPMode::ThreadSafe> Combined;
	if (!BuildResidents(&NewWindow, MovementCorridor.Get(), Combined, OutError)) return false;
	if (bInProduceDelta)
	{
		if (!TVoxelFineSetDelta<FVoxelFineShardKey>::TryCalculate(GetCurrent().Shards, NewWindow.Shards,
			Decision.WindowDifference, OutError, Resources, Consumer) ||
			!TVoxelFineSetDelta<FVoxelFineShardKey>::TryCalculate(GetResidentShards(), *Combined,
			Decision.Residency, OutError, Resources, Consumer))
		{
			return false;
		}
	}
	Decision.bStartedPending = true;
	Pending = WindowCapacity.Lease ? VoxelBoundedAllocation::MakeWorkerShared<TOptional<FVoxelFineWindow>>(WindowCapacity.Lease, MoveTemp(NewWindow)) :
		MakeShared<TOptional<FVoxelFineWindow>, ESPMode::ThreadSafe>(MoveTemp(NewWindow));
	Residents = MoveTemp(Combined);
	NextWindowSerial = Serial;
	++ResidencyRevision;
	OutDecision = MoveTemp(Decision);
	OutError.Reset();
	return true;
}

bool FVoxelFineResidency::CommitPending(const uint64 InExpectedSerial,
	TFunctionRef<FVoxelFineShardReadiness(const FVoxelFineShardKey&)> InReadiness,
	TFunctionRef<bool(const FIntVector&)> InCollisionReady,
	const FVoxelFineSafetyContext& InSafetyContext,
	TFunctionRef<FVoxelFineSectionCoverage(const FIntVector&)> InCommittedCoverage,
	TVoxelFineSetDelta<FVoxelFineShardKey>& OutDelta, FString& OutError, const bool bInProduceDelta)
{
	if (!GetPending().IsSet() || GetPending()->Serial != InExpectedSerial)
	{
		OutError = TEXT("Pending Window 身份已失效");
		return false;
	}
	for (const FIntVector& Key : GetGuard())
	{
		if (!InCollisionReady(Key))
		{
			OutError = TEXT("Pending Window 的前向碰撞尚未提交");
			return false;
		}
	}
	// 新增分片通常最后就绪。先检查它们，再验证重叠区域的当前版本。
	const auto IsShardReady = [&InReadiness](const FVoxelFineShardKey& Key)
	{
		const FVoxelFineShardReadiness Evidence = InReadiness(Key);
		return Evidence.bDataCurrent && Evidence.bGeometryCurrent && Evidence.bHighResolutionPresented;
	};
	for (const bool bCheckRetained : {false, true})
	{
		for (const FVoxelFineShardKey& Key : GetPending()->Shards)
		{
			if (GetCurrent().Shards.Contains(Key) == bCheckRetained && !IsShardReady(Key))
			{
				OutError = TEXT("Pending Window 尚未形成当前版本的连续高分辨率覆盖");
				return false;
			}
		}
	}
	FVoxelFineSafetyResult Safety;
	return EvaluateSafety(InSafetyContext, InCommittedCoverage, Safety, OutError, false) &&
		AdoptVerifiedWindow(InExpectedSerial, InSafetyContext.CoverageRootSerial, Safety, false, bInProduceDelta ? &OutDelta : nullptr, OutError);
}

bool FVoxelFineResidency::AdoptVerifiedWindow(const uint64 InExpectedSerial, const uint64 InCoverageRootSerial,
	const FVoxelFineSafetyResult& InSafety, const bool bInMovementHandoff, TVoxelFineSetDelta<FVoxelFineShardKey>* OutDelta, FString& OutError,
	FVoxelFineHandoffBlock* OutWindowBlock)
{
	if (!GetPending().IsSet() || GetPending()->Serial != InExpectedSerial)
	{
		OutError = TEXT("玩家不在本次候选服务窗口内或候选身份已失效");
		return false;
	}
	const bool bProved = bInMovementHandoff ? InSafety.bHistoryCovered && InSafety.bConnectionCovered : InSafety.IsSafe();
	if (!bProved || !InCoverageRootSerial || InSafety.CoverageRootSerial != InCoverageRootSerial)
	{
		OutError = TEXT("保护区和连续扫掠尚未取得同一当前根的视觉与碰撞回执");
		return false;
	}
	// 历史路径仍需要发布证明；新服务窗口只需继续持有当前位置、保护区及前方预测段。
	const auto& Sweep = bInMovementHandoff ? InSafety.ForecastSections : InSafety.SweptSections;
	const auto& Window = GetPending()->Bounds;
	const auto Outside = [&](const FIntVector& InSection)
	{
		if (OutWindowBlock) *OutWindowBlock = {EVoxelFineSafetyStage::Window, InSection, EVoxelFineReceiptMissing::Window};
		OutError = TEXT("Fine candidate does not retain the required movement section");
		return false;
	};
	FIntVector PlayerOrigin;
	if (!FVoxelFineSpatial::TrySnap(LastPosition, VoxelBlock::Size, PlayerOrigin)) return false;
	if (!Window.Contains(LastPosition)) return Outside(PlayerOrigin / VoxelBlock::Size);
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const bool bBelow = int64(Sweep.Min[Axis]) * VoxelBlock::Size < Window.Min[Axis];
		if (bBelow || int64(Sweep.Max[Axis]) * VoxelBlock::Size > Window.Max[Axis])
		{
			// 对斜向移动也返回实际扫到的区段。
			FFineMovementSweep Actual;
			const FVector Now(LastPosition);
			const FVector From = bInMovementHandoff ? Now : FVector(InSafety.Movement.From);
			if (!Actual.Initialize(From, bInMovementHandoff ? Now + LastVelocity * LastPredictionSeconds : Now,
				GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError)) return false;
			TOptional<FIntVector> First;
			double FirstTime = MAX_dbl;
			const auto FindOutside = [&](const FIntVector& Key, const double Entry)
			{
				const auto Cells = SectionCellBounds({Key, Key + FIntVector(1)});
				if (FVoxelFineSpatial::ContainsBounds(Window, Cells)) return;
				if (!First || Entry < FirstTime || (Entry == FirstTime && BeforeSection(Key, First.GetValue())))
				{
					First = Key;
					FirstTime = Entry;
				}
			};
			Actual.Visit(FindOutside);
			if (!First && !bInMovementHandoff)
			{
				if (!Actual.Initialize(Now, Now + LastVelocity * LastPredictionSeconds, GuardRadiusCells, WorldMinZ, WorldMaxZ, OutError)) return false;
				Actual.Visit(FindOutside);
			}
			if (First) return Outside(First.GetValue());
			break;
		}
	}
	for (const FIntVector& Key : GetGuard())
	{
		const FVoxelGenerationBounds Bounds{Key * VoxelBlock::Size, (Key + FIntVector(1)) * VoxelBlock::Size};
		if (!FVoxelFineSpatial::ContainsBounds(Window, Bounds))
		{
			return Outside(Key);
		}
	}
	if (OutDelta && !TVoxelFineSetDelta<FVoxelFineShardKey>::TryCalculate(GetResidentShards(), GetPending()->Shards,
		*OutDelta, OutError, Resources, Consumer))
	{
		return false;
	}
	if (bInMovementHandoff)
	{
		PreviousMovementWindowBounds = GetCurrent().Bounds;
	}
	else
	{
		PreviousMovementWindowBounds.Reset();
	}
	CurrentOptional = Pending;
	Current.Reset();
	Pending.Reset();
	Residents.Reset();
	MovementCorridor.Reset();
	++ResidencyRevision;
	OutError.Reset();
	return true;
}

TVoxelFineSetDelta<FVoxelFineShardKey> FVoxelFineResidency::AbandonPending()
{
	TVoxelFineSetDelta<FVoxelFineShardKey> Delta;
	FString Error;
	const bool bSuccess = TryAbandonPending(Delta, Error);
	checkf(bSuccess, TEXT("%s"), *Error);
	return Delta;
}

bool FVoxelFineResidency::TryAbandonPending(TVoxelFineSetDelta<FVoxelFineShardKey>& OutDelta,
	FString& OutError, const bool bInProduceDelta)
{
	TSharedPtr<const TSet<FVoxelFineShardKey>, ESPMode::ThreadSafe> Kept;
	if (!BuildResidents(nullptr, MovementCorridor.Get(), Kept, OutError)) return false;
	if (bInProduceDelta && !TVoxelFineSetDelta<FVoxelFineShardKey>::TryCalculate(GetResidentShards(),
		Kept ? *Kept : GetCurrent().Shards, OutDelta, OutError, Resources, Consumer))
	{
		return false;
	}
	if (GetPending().IsSet())
	{
		Pending.Reset();
		Residents = MoveTemp(Kept);
		++ResidencyRevision;
	}
	OutError.Reset();
	return true;
}

TSet<FVoxelFineShardKey> FVoxelFineResidency::ResidentShards() const
{
	return GetResidentShards();
}

const TSet<FVoxelFineShardKey>& FVoxelFineResidency::GetResidentShards() const
{
	return Residents ? *Residents : GetCurrent().Shards;
}

bool FVoxelFineResidency::Retains(const FVoxelFineShardKey& InKey) const
{
	return GetResidentShards().Contains(InKey);
}

const FVoxelFineWindow& FVoxelFineResidency::GetCurrent() const
{
	static const FVoxelFineWindow Empty;
	return Current ? *Current : CurrentOptional ? CurrentOptional->GetValue() : Empty;
}

const TOptional<FVoxelFineWindow>& FVoxelFineResidency::GetPending() const
{
	static const TOptional<FVoxelFineWindow> Empty;
	return Pending ? *Pending : Empty;
}

const TSet<FIntVector>& FVoxelFineResidency::GetGuard() const
{
	static const TSet<FIntVector> Empty;
	return Guard ? *Guard : Empty;
}

uint64 FVoxelFineResidency::GetRuntimeDemandRevision() const
{
	return RuntimeDemandRevision;
}

uint64 FVoxelFineResidency::GetResidencyRevision() const
{
	return ResidencyRevision;
}

uint64 FVoxelFineResidency::GetPriorityRevision() const
{
	return PriorityRevision;
}

void FVoxelFineResidency::Reset()
{
	const uint64 PreviousSerial = NextWindowSerial;
	*this = {};
	NextWindowSerial = PreviousSerial;
}

uint64 FVoxelFineResidencyLeases::GetAllocatedBytes() const
{
	uint64 Bytes = VoxelGenerationAllocation::AllocatedBytes(Sources) + VoxelGenerationAllocation::AllocatedBytes(Counts);
	for (const auto& Pair : Sources) Bytes += VoxelGenerationAllocation::AllocatedBytes(Pair.Value);
	return Bytes;
}

TSharedPtr<FVoxelFineResidencyLeases, ESPMode::ThreadSafe> FVoxelFineResidencyLeases::Capture(
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer, FString& OutError) const
{
	const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineResidencyLeases>() + GetAllocatedBytes();
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	if (InResources)
	{
		if (Bytes > InResources->Snapshot().Limits.InputBytes)
		{ OutError = TEXT("Oversized: Fine multi-Source lease root"); return nullptr; }
		if (!InResources->Acquire(InConsumer, EVoxelTerrainResourcePool::Input, Bytes, Lease))
		{ OutError = TEXT("CapacityBlocked: Fine multi-Source lease root"); return nullptr; }
	}
	auto Result = Lease ? VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineResidencyLeases>(Lease, *this) :
		MakeShared<FVoxelFineResidencyLeases, ESPMode::ThreadSafe>(*this);
	Result->Resources = MoveTemp(InResources); Result->Consumer = InConsumer; Result->StorageLease = MoveTemp(Lease);
	check(Result->GetAllocatedBytes() <= GetAllocatedBytes());
	OutError.Reset();
	return Result;
}

bool FVoxelFineResidencyLeases::TrySetSource(const FGuid& InSource, const TSet<FVoxelFineShardKey>& InShards,
	TVoxelFineSetDelta<FVoxelFineShardKey>& OutDelta, FString& OutError)
{
	if (!InSource.IsValid()) { OutError = TEXT("Fine lease requires a stable Source"); return false; }
	const TSet<FVoxelFineShardKey>* Previous = Sources.Find(InSource);
	const int32 PreviousCount = Previous ? Previous->Num() : 0;
	const int64 MaximumCounts64 = int64(Counts.Num()) + InShards.Num();
	const int64 RetainedRows64 = int64(PreviousCount) + InShards.Num();
	if (MaximumCounts64 > MAX_int32 || RetainedRows64 > MAX_int32 || Sources.Num() == MAX_int32)
	{ OutError = TEXT("Oversized: Fine multi-Source lease rows"); return false; }
	const uint64 Metadata = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineResidencyLeases>();
	uint64 OtherSourceBytes = 0;
	for (const auto& Pair : Sources) if (Pair.Key != InSource) OtherSourceBytes += VoxelGenerationAllocation::AllocatedBytes(Pair.Value);
	const TSet<FVoxelFineShardKey> ReplacementShape;
	const uint64 NewBytes = Metadata + OtherSourceBytes +
		VoxelGenerationAllocation::Private::SetReserveBytes<FVoxelFineShardKey>(ReplacementShape, InShards.Num()) +
		VoxelGenerationAllocation::Private::SetReserveBytes<TPair<FGuid, TSet<FVoxelFineShardKey>>>(Sources, Sources.Num() + 1) +
		VoxelGenerationAllocation::Private::SetReserveBytes<TPair<FVoxelFineShardKey, int32>>(Counts, int32(MaximumCounts64));
	TVoxelFineSetDelta<FVoxelFineShardKey> Global;
	if (Resources)
	{
		const uint64 Peak = Metadata + GetAllocatedBytes() + NewBytes;
		const uint64 DeltaBytes = VoxelBoundedAllocation::SetBytes<FVoxelFineShardKey>(InShards.Num()) +
			VoxelBoundedAllocation::SetBytes<FVoxelFineShardKey>(PreviousCount) +
			VoxelBoundedAllocation::SetBytes<FVoxelFineShardKey>(int32(RetainedRows64));
		const auto Limits = Resources->Snapshot().Limits;
		if (Peak > Limits.InputBytes || DeltaBytes > Limits.InputBytes)
		{ OutError = TEXT("Oversized: Fine multi-Source lease allocation peak"); return false; }
		if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
			FMath::Max<uint64>(1, DeltaBytes), Global.ResourceLease) ||
			(!StorageLease && !Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input, Peak, StorageLease)) ||
			!StorageLease->Resize(Peak))
		{ OutError = TEXT("CapacityBlocked: Fine multi-Source lease allocation peak"); return false; }
	}
	Global.Added.Reserve(InShards.Num()); Global.Removed.Reserve(PreviousCount); Global.Retained.Reserve(int32(RetainedRows64));
	TSet<FVoxelFineShardKey> Replacement;
	Replacement.Reserve(InShards.Num());
	for (const auto& Key : InShards) Replacement.Add(Key);
	Sources.Reserve(Sources.Num() + 1); Counts.Reserve(int32(MaximumCounts64));
	Previous = Sources.Find(InSource);
	for (const FVoxelFineShardKey& Key : InShards)
	{
		if (Previous && Previous->Contains(Key)) { Global.Retained.Add(Key); continue; }
		int32& Count = Counts.FindOrAdd(Key);
		check(Count < MAX_int32);
		if (Count++ == 0) Global.Added.Add(Key);
		else Global.Retained.Add(Key);
	}
	if (Previous) for (const FVoxelFineShardKey& Key : *Previous)
	{
		if (InShards.Contains(Key)) continue;
		int32& Count = Counts.FindChecked(Key);
		check(Count > 0);
		if (--Count == 0) { Counts.Remove(Key); Global.Removed.Add(Key); }
		else Global.Retained.Add(Key);
	}
	Sources.FindOrAdd(InSource) = MoveTemp(Replacement);
	check(GetAllocatedBytes() + Metadata <= NewBytes);
	if (StorageLease)
	{
		const bool bResized = StorageLease->Resize(FMath::Max<uint64>(1, NewBytes));
		check(bResized);
	}
	OutDelta = MoveTemp(Global);
	OutError.Reset();
	return true;
}

bool FVoxelFineResidencyLeases::TryRemoveSource(const FGuid& InSource,
	TVoxelFineSetDelta<FVoxelFineShardKey>& OutDelta, FString& OutError)
{
	if (!TrySetSource(InSource, {}, OutDelta, OutError)) return false;
	Sources.Remove(InSource);
	return true;
}

TVoxelFineSetDelta<FVoxelFineShardKey> FVoxelFineResidencyLeases::SetSource(const FGuid& InSource,
	const TSet<FVoxelFineShardKey>& InShards)
{
	TVoxelFineSetDelta<FVoxelFineShardKey> Delta;
	FString Error;
	const bool bSuccess = TrySetSource(InSource, InShards, Delta, Error);
	checkf(bSuccess, TEXT("%s"), *Error);
	return Delta;
}

TVoxelFineSetDelta<FVoxelFineShardKey> FVoxelFineResidencyLeases::RemoveSource(const FGuid& InSource)
{
	TVoxelFineSetDelta<FVoxelFineShardKey> Delta;
	FString Error;
	const bool bSuccess = TryRemoveSource(InSource, Delta, Error);
	checkf(bSuccess, TEXT("%s"), *Error);
	return Delta;
}
bool FVoxelFineResidencyLeases::IsRetained(const FVoxelFineShardKey& InKey) const
{
	return ReferenceCount(InKey) > 0;
}

int32 FVoxelFineResidencyLeases::ReferenceCount(const FVoxelFineShardKey& InKey) const
{
	const int32* Count = Counts.Find(InKey);
	return Count ? *Count : 0;
}

void FVoxelFineResidencyLeases::Reset()
{
	Sources.Reset();
	Counts.Reset();
}
