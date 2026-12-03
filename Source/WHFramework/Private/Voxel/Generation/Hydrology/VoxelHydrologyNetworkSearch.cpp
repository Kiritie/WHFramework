#include "Voxel/Generation/Hydrology/VoxelHydrologyNetworkSearch.h"

#include "Voxel/Generation/VoxelGenerationMath.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace
{
	// INDEX_NONE 表示没有下界路径；该值表示已有不依赖开放边界的真实水源路径。
	constexpr int32 PhysicalSpillWitness = -2;
#if !UE_BUILD_SHIPPING
	// 仅记录进程累计的诊断样本，不参与求解或持有图。
	TAtomic<uint64> GHydrologyNetworkIndexFastSamples{0};
	TAtomic<uint64> GHydrologyNetworkIndexFallbackSamples{0};
	TAtomic<uint64> GHydrologyNetworkIndexMismatchSamples{0};
	TAtomic<uint64> GHydrologyNetworkIndexNextMismatchLogMilliseconds{0};
	thread_local uint32 GHydrologyNetworkEdgeSampleCounter = 0;
#endif

	bool HydrologyNetworkCellLess(const FIntPoint& InFirst, const FIntPoint& InSecond)
	{
		return InFirst.X < InSecond.X || (InFirst.X == InSecond.X && InFirst.Y < InSecond.Y);
	}

	int32 HydrologyNetworkCapacity(const int32 InCount)
	{
		return int32(FMath::Min<int64>(MAX_int32, FMath::Max<int64>(16, int64(InCount) * 2)));
	}
}

const FVoxelHydrologyNetworkCell* FVoxelHydrologyNetworkResult::Find(const FIntPoint& InCell) const
{
	int32 Lower = 0;
	int32 Upper = Cells.Num();
	while (Lower < Upper)
	{
		const int32 Middle = Lower + (Upper - Lower) / 2;
		if (HydrologyNetworkCellLess(Cells[Middle].Cell, InCell))
		{
			Lower = Middle + 1;
		}
		else
		{
			Upper = Middle;
		}
	}
	return Cells.IsValidIndex(Lower) && Cells[Lower].Cell == InCell ? &Cells[Lower] : nullptr;
}

uint64 FVoxelHydrologyNetworkResult::GetAllocatedBytes() const
{
	return VoxelGenerationAllocation::AllocatedBytes(Cells);
}

bool FVoxelHydrologyNetworkResult::HasEquivalentOutput(const FVoxelHydrologyNetworkResult& InOther) const
{
	return Generation == InOther.Generation && InputFingerprint == InOther.InputFingerprint && Fingerprint == InOther.Fingerprint &&
		Threshold == InOther.Threshold && Cells == InOther.Cells;
}

FVoxelHydrologyNetworkSearch::FVoxelHydrologyNetworkSearch()
{
}

FVoxelHydrologyNetworkSearch::~FVoxelHydrologyNetworkSearch()
{
}

bool FVoxelHydrologyNetworkSearch::Initialize(const FIntPoint& InSeedNode, const int32 InCellSize,
	const int32 InRegionSide, const uint64 InGeneration, FString& OutError)
{
	if (Stage != EStage::None || InCellSize <= 0 || InRegionSide <= 0 || InRegionSide > 4096 || !InGeneration)
	{
		OutError = TEXT("Invalid hydrology network generation or dimensions");
		return false;
	}
	const int64 Lower = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, InCellSize);
	const int64 Upper = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, InCellSize);
	if (InSeedNode.X < Lower || InSeedNode.Y < Lower || InSeedNode.X > Upper || InSeedNode.Y > Upper)
	{
		OutError = TEXT("Hydrology network seed is outside the physical world");
		return false;
	}
	Minimum = FIntPoint(int32(Lower), int32(Lower));
	Maximum = FIntPoint(int32(Upper), int32(Upper));
	Seed = InSeedNode;
	CellSize = InCellSize;
	RegionSide = InRegionSide;
	Result.Generation = InGeneration;
	PendingRegion = FIntPoint(VoxelGeneration::FloorDivide(Seed.X, RegionSide), VoxelGeneration::FloorDivide(Seed.Y, RegionSide));
	Stage = EStage::LoadRegion;
	OutError.Reset();
	return true;
}

bool FVoxelHydrologyNetworkSearch::InitializeRegion(const FIntPoint& InSeedNode, const int32 InCellSize,
	const int32 InRegionSide, const uint64 InGeneration, FString& OutError)
{
	if (!Initialize(InSeedNode, InCellSize, InRegionSide, InGeneration, OutError)) return false;
	bEntireRegion = true;
	return true;
}

EVoxelHydrologyClosureRead FVoxelHydrologyNetworkSearch::ReadRegion(const FIntPoint& InCoordinate, FReadRegion InRead,
	int32& OutRegion, const FVoxelHydrologyRegionGraph*& OutGraph, FString& OutError)
{
	++RegionReadRequests;
	OutGraph = nullptr;
	const int32* Existing = ByRegion.Find(InCoordinate);
	if (Existing && Regions[*Existing].SliceGraph)
	{
		++SliceGraphHits;
		OutRegion = *Existing;
		OutGraph = Regions[*Existing].SliceGraph;
		OutError.Reset();
		return EVoxelHydrologyClosureRead::Ready;
	}
	const auto Read = InRead(InCoordinate, OutGraph, OutError);
	if (Read != EVoxelHydrologyClosureRead::Ready)
	{
		return Read;
	}
	if (!OutGraph)
	{
		OutError = TEXT("Hydrology network requires the frozen nonoverlapping physical region core");
		return EVoxelHydrologyClosureRead::Failed;
	}
	if (!OutGraph->ValidateCore(InCoordinate, CellSize, RegionSide, Result.Generation, OutError))
	{
		return EVoxelHydrologyClosureRead::Failed;
	}
	if (Existing)
	{
		auto& Region = Regions[*Existing];
		if (Region.Fingerprint != OutGraph->Fingerprint || Region.InputFingerprint != OutGraph->InputFingerprint)
		{
			OutError = TEXT("Hydrology network region changed after admission");
			return EVoxelHydrologyClosureRead::Failed;
		}
		OutRegion = *Existing;
		Region.SliceGraph = OutGraph;
		Region.NextSliceRegion = FirstSliceRegion;
		FirstSliceRegion = OutRegion;
		return EVoxelHydrologyClosureRead::Ready;
	}
	if (Regions.Num() == MAX_int32)
	{
		OutError = TEXT("Oversized: hydrology network region count");
		return EVoxelHydrologyClosureRead::Failed;
	}
	if (Regions.Num() == Regions.Max() && !VoxelGenerationAllocation::RetainArray(Regions, HydrologyNetworkCapacity(Regions.Num()), OutError))
	{
		return EVoxelHydrologyClosureRead::Failed;
	}
	if (ByRegion.Num() == RegionMapCapacity)
	{
		const int32 Capacity = HydrologyNetworkCapacity(RegionMapCapacity);
		if (!VoxelGenerationAllocation::RetainMap(ByRegion, Capacity, OutError))
		{
			return EVoxelHydrologyClosureRead::Failed;
		}
		RegionMapCapacity = Capacity;
	}
	OutRegion = Regions.Add({InCoordinate, OutGraph->InputFingerprint, OutGraph->Fingerprint, OutGraph, FirstSliceRegion});
	FirstSliceRegion = OutRegion;
	ByRegion.Add(InCoordinate, OutRegion);
	Result.InputFingerprint ^= VoxelGeneration::Mix(OutGraph->Fingerprint ^ OutGraph->InputFingerprint ^
		VoxelGeneration::Mix((uint64(uint32(InCoordinate.X)) << 32) | uint32(InCoordinate.Y)));
	return EVoxelHydrologyClosureRead::Ready;
}

EVoxelHydrologyClosureRead FVoxelHydrologyNetworkSearch::ReadKnownRegion(const int32 InRegion, FReadRegion InRead,
	const FVoxelHydrologyRegionGraph*& OutGraph, FString& OutError)
{
	if (const auto* Graph = Regions[InRegion].SliceGraph)
	{
		++RegionReadRequests;
		++SliceGraphHits;
		OutGraph = Graph;
		OutError.Reset();
		return EVoxelHydrologyClosureRead::Ready;
	}
	const FIntPoint Coordinate = Regions[InRegion].Coordinate;
	int32 Found = INDEX_NONE;
	return ReadRegion(Coordinate, InRead, Found, OutGraph, OutError);
}

bool FVoxelHydrologyNetworkSearch::AppendNode(const int32 InRegion, const int32 InLocalIndex,
	const FVoxelHydrologyRegionGraph& InGraph, int32& OutIndex, FString& OutError)
{
	if (!InGraph.Nodes.IsValidIndex(InLocalIndex))
	{
		OutError = TEXT("Hydrology network connection has no retained regional node");
		return false;
	}
	const auto& Source = InGraph.Nodes[InLocalIndex];
	if (const int32* Existing = ByCell.Find(Source.Cell))
	{
		OutIndex = *Existing;
		return true;
	}
	if (!Nodes.ReserveOne(OutError))
	{
		return false;
	}
	if (ByCell.Num() == CellMapCapacity)
	{
		const int32 Capacity = HydrologyNetworkCapacity(CellMapCapacity);
		if (!VoxelGenerationAllocation::RetainMap(ByCell, Capacity, OutError))
		{
			return false;
		}
		CellMapCapacity = Capacity;
	}
	FNode Node;
	Node.Cell = Source.Cell;
	Node.Region = InRegion;
	Node.LocalIndex = InLocalIndex;
	Node.GroundZ = Source.GroundZ;
	Node.WaterZ = Source.WaterZ;
	Node.EdgeCount = Source.EdgeCount;
	Node.BoundaryFaces = Source.BoundaryFaces;
	Node.UnknownFaces = Source.BoundaryFaces & 0x0f;
	OutIndex = Nodes.Add(Node);
	ByCell.Add(Source.Cell, OutIndex);
	return true;
}

template<FVoxelHydrologyNetworkSearch::EStage Use>
EVoxelHydrologyClosureRead FVoxelHydrologyNetworkSearch::ReadConnection(const FNode& Node, int32& InOutSlot,
	FReadRegion InRead, FNodeEdges& Edges, FConnection& OutConnection, FString& OutError)
{
	if (InOutSlot < Node.EdgeCount)
	{
		if (Edges.Node != &Node)
		{
			const FVoxelHydrologyRegionGraph* Graph = nullptr;
			const auto Read = ReadKnownRegion(Node.Region, InRead, Graph, OutError);
			if (Read != EVoxelHydrologyClosureRead::Ready) return Read;
			Edges = {&Node, Graph, &Graph->Nodes[Node.LocalIndex]};
			++NodeEdgeBindings;
		}
		OutConnection.Edge = Edges.Source->Edges[InOutSlot];
		const auto& Edge = Edges.Graph->Edges[OutConnection.Edge];
		OutConnection.bFromFirst = Edge.First == Node.LocalIndex;
		const int32 Other = OutConnection.bFromFirst ? Edge.Second : Edge.First;
		if constexpr (Use == EStage::Parents)
			OutConnection.FirstStep = OutConnection.bFromFirst ? Edge.FirstStep : Edge.LastStep;
		OutConnection.BarrierZ = Edge.BarrierZ;
		if constexpr (Use == EStage::Plateaus || Use == EStage::Parents) OutConnection.Steps = Edge.CellSteps;
		++RegionEdgeVisits;
		const FRegion& Region = Regions[Node.Region];
		const bool bFastCandidate = Region.bContiguousNodes;
		if (bFastCandidate)
		{
			OutConnection.Neighbor = Region.FirstNode + Other;
		}
		else if (const int32* Existing = ByCell.Find(Edges.Graph->Nodes[Other].Cell))
		{
			OutConnection.Neighbor = *Existing;
		}
#if !UE_BUILD_SHIPPING
		// 每个线程独立采样，避免每条边访问进程级原子计数。
		if ((++GHydrologyNetworkEdgeSampleCounter & 1023u) == 0u)
		{
			const FIntPoint& OtherCell = Edges.Graph->Nodes[Other].Cell;
			if (bFastCandidate)
			{
				GHydrologyNetworkIndexFastSamples.IncrementExchange();
			}
			else
			{
				GHydrologyNetworkIndexFallbackSamples.IncrementExchange();
			}
			const int32* Original = ByCell.Find(OtherCell);
			const int32 OriginalNeighbor = Original ? *Original : INDEX_NONE;
			if (OutConnection.Neighbor != OriginalNeighbor)
			{
				const int32 ObservedNeighbor = OutConnection.Neighbor;
				OutConnection.Neighbor = OriginalNeighbor;
				GHydrologyNetworkIndexMismatchSamples.IncrementExchange();
				const uint64 Now = uint64(FPlatformTime::Seconds() * 1000.0);
				uint64 Expected = GHydrologyNetworkIndexNextMismatchLogMilliseconds.Load();
				if (Now >= Expected && GHydrologyNetworkIndexNextMismatchLogMilliseconds.CompareExchange(Expected, Now + 5000))
				{
					UE_LOG(LogTemp, Error, TEXT("Voxel hydrology network index sample mismatch: generation=%llu cell=(%d,%d) node=%d local=%d other=%d actual=%d expected=%d"),
						Result.Generation, OtherCell.X, OtherCell.Y, ByCell.FindChecked(Node.Cell), Node.LocalIndex, Other, ObservedNeighbor, OriginalNeighbor);
				}
			}
		}
#endif
		// 只有锚点阶段的下降邻边会读取该距离，其他情况无需计算。
		if constexpr (Use == EStage::Anchors)
		{
			if (OutConnection.Neighbor != INDEX_NONE && Edge.BarrierZ <= Node.Potential.SpillZ &&
				Nodes[OutConnection.Neighbor].Potential.SpillZ < Node.Potential.SpillZ)
			{
				++BarrierDistanceQueries;
				OutConnection.LastBarrierDistance = Edges.Graph->GetLastBarrierDistance(OutConnection.Edge, OutConnection.bFromFirst);
			}
		}
		return EVoxelHydrologyClosureRead::Ready;
	}
	while (InOutSlot < Node.EdgeCount + 4 && !(Node.BoundaryFaces & (1 << (InOutSlot - Node.EdgeCount)))) ++InOutSlot;
	if (InOutSlot >= Node.EdgeCount + 4)
	{
		OutConnection.bAtEnd = true;
		return EVoxelHydrologyClosureRead::Ready;
	}
	const int32 Face = InOutSlot - Node.EdgeCount;
	OutConnection.Neighbor = Node.AcrossFace[Face];
	if (OutConnection.Neighbor != INDEX_NONE)
	{
		const auto& Other = Nodes[OutConnection.Neighbor];
		OutConnection.BarrierZ = FMath::Max(Node.IsReceiver() ? Node.WaterZ : Node.GroundZ, Other.IsReceiver() ? Other.WaterZ : Other.GroundZ);
		if constexpr (Use == EStage::Plateaus || Use == EStage::Parents) OutConnection.Steps = 1;
		if constexpr (Use == EStage::Parents) OutConnection.FirstStep = Other.Cell;
		if constexpr (Use == EStage::Anchors)
			OutConnection.LastBarrierDistance = (Other.IsReceiver() ? Other.WaterZ : Other.GroundZ) == OutConnection.BarrierZ ? 1 : 0;
	}
	return EVoxelHydrologyClosureRead::Ready;
}

bool FVoxelHydrologyNetworkSearch::ResolveNeighborPotential(const FNode& Node, const FConnection& InConnection,
	const FNodeEdges& Edges, FVoxelHydrologyRegionPotential& OutPotential, FString& OutError) const
{
	const auto& Other = Nodes[InConnection.Neighbor];
	if (InConnection.Steps == 1)
	{
		OutPotential = Other.Potential;
		return true;
	}
	// 多步边一定属于刚由 ReadConnection 绑定的同一冻结区域图。
	check(Edges.Node == &Node && Edges.Graph);
	const auto& Edge = Edges.Graph->Edges[InConnection.Edge];
	FVoxelHydrologyRegionRoute Route;
	if (!Edges.Graph->ResolveProfile(InConnection.Edge, InConnection.bFromFirst ? 0 : Edge.ProfileCount - 1,
		InConnection.bFromFirst ? Node.Potential : Other.Potential,
		InConnection.bFromFirst ? Other.Potential : Node.Potential, Route, OutError))
	{
		return false;
	}
	OutPotential = Route.Potential;
	return true;
}

bool FVoxelHydrologyNetworkSearch::IsSolveRoot(const FNode& InNode) const
{
	return InNode.IsReceiver() || (bSolvingLower && InNode.UnknownFaces != 0);
}

bool FVoxelHydrologyNetworkSearch::EventLess(const FEvent& InFirst, const FEvent& InSecond) const
{
	if (InFirst.Plane != InSecond.Plane)
	{
		return InFirst.Plane < InSecond.Plane;
	}
	if (InFirst.Distance != InSecond.Distance)
	{
		return InFirst.Distance < InSecond.Distance;
	}
	return HydrologyNetworkCellLess(Nodes[InFirst.Index].Cell, Nodes[InSecond.Index].Cell);
}

bool FVoxelHydrologyNetworkSearch::Push(const FEvent& InEvent, FString& OutError)
{
	if (Frontier.Num() == MAX_int32)
	{
		OutError = TEXT("Oversized: hydrology network frontier");
		return false;
	}
	if (Frontier.Num() == Frontier.Max() && !VoxelGenerationAllocation::RetainArray(Frontier, HydrologyNetworkCapacity(Frontier.Num()), OutError))
	{
		return false;
	}
	int32 Index = Frontier.Add(InEvent);
	while (Index > 0)
	{
		const int32 Parent = (Index - 1) / 2;
		if (!EventLess(InEvent, Frontier[Parent]))
		{
			break;
		}
		Frontier[Index] = Frontier[Parent];
		Index = Parent;
	}
	Frontier[Index] = InEvent;
	return true;
}

FVoxelHydrologyNetworkSearch::FEvent FVoxelHydrologyNetworkSearch::Pop()
{
	check(!Frontier.IsEmpty());
	const FEvent Event = Frontier[0];
	const FEvent Last = Frontier.Last();
	Frontier.RemoveAt(Frontier.Num() - 1, 1, EAllowShrinking::No);
	if (Frontier.IsEmpty()) return Event;
	int32 Index = 0;
	while (int64(Index) * 2 + 1 < Frontier.Num())
	{
		int32 Child = Index * 2 + 1;
		if (Child + 1 < Frontier.Num() && EventLess(Frontier[Child + 1], Frontier[Child]))
		{
			++Child;
		}
		if (!EventLess(Frontier[Child], Last))
		{
			break;
		}
		Frontier[Index] = Frontier[Child];
		Index = Child;
	}
	Frontier[Index] = Last;
	return Event;
}

EVoxelHydrologyNetworkStep FVoxelHydrologyNetworkSearch::Failure(FString& OutError) const
{
	if (OutError == TEXT("Canceled"))
	{
		return EVoxelHydrologyNetworkStep::Canceled;
	}
	if (OutError.StartsWith(TEXT("CapacityBlocked")))
	{
		return EVoxelHydrologyNetworkStep::CapacityBlocked;
	}
	if (OutError.IsEmpty())
	{
		OutError = TEXT("Invalid hydrology network state or input");
	}
	return EVoxelHydrologyNetworkStep::Failed;
}

EVoxelHydrologyNetworkStep FVoxelHydrologyNetworkSearch::ReadFailure(const EVoxelHydrologyClosureRead InRead, FString& OutError) const
{
	return InRead == EVoxelHydrologyClosureRead::Pending ? EVoxelHydrologyNetworkStep::NeedInput : Failure(OutError);
}

EVoxelHydrologyNetworkStep FVoxelHydrologyNetworkSearch::Advance(const uint64 InGeneration, FReadRegion InReadRegion,
	int32 InWorkBudget, FString& OutError, const TAtomic<bool>* InCancel, const double InDeadlineSeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyControlSearch);
	// 原读取者只保证本次 Advance 的冻结图有效；所有返回路径都归还借用指针。
	ON_SCOPE_EXIT
	{
		while (FirstSliceRegion != INDEX_NONE)
		{
			FRegion& Region = Regions[FirstSliceRegion];
			FirstSliceRegion = Region.NextSliceRegion;
			Region.NextSliceRegion = INDEX_NONE;
			Region.SliceGraph = nullptr;
		}
	};
	// 续跑可能更换 Worker；跨线程共享的节流仅限制日志，不参与求解状态。
	static TAtomic<uint64> NextDiagnosticMilliseconds{0};
	const uint64 Now = uint64(FPlatformTime::Seconds() * 1000.0);
	uint64 Expected = NextDiagnosticMilliseconds.Load();
	if (Now >= Expected && NextDiagnosticMilliseconds.CompareExchange(Expected, Now + 5000))
	{
		FString IndexSamples;
#if !UE_BUILD_SHIPPING
		IndexSamples = FString::Printf(TEXT(" processIndexFastSamples=%llu processIndexFallbackSamples=%llu processIndexMismatchSamples=%llu samplePeriodPerThread=1024"),
			GHydrologyNetworkIndexFastSamples.Load(), GHydrologyNetworkIndexFallbackSamples.Load(), GHydrologyNetworkIndexMismatchSamples.Load());
#endif
		UE_LOG(LogTemp, Display, TEXT("Voxel macro control progress: generation=%llu seed=(%d,%d) stage=%d lower=%d nodes=%d regions=%d cursor=%d frontier=%d directionExpansions=%d receiverExpansions=%d regionReadRequests=%llu sliceGraphHits=%llu regionEdgeVisits=%llu barrierDistanceQueries=%llu parentProfilesResolved=%llu parentProfilesReused=%llu nodeEdgeBindings=%llu batchedEdgeSteps=%llu upperSpillReusedNodes=%llu upperSpillBoundarySeeds=%llu lowerSpillReusedNodes=%llu lowerSpillRecomputedNodes=%llu lowerSpillBoundarySeeds=%llu%s"),
			Result.Generation, Seed.X, Seed.Y, int32(Stage), bSolvingLower ? 1 : 0, Nodes.Num(), Regions.Num(), Cursor, Frontier.Num(), DirectionProofExpansions, ReceiverProofExpansions, RegionReadRequests, SliceGraphHits, RegionEdgeVisits, BarrierDistanceQueries, ResolvedParentProfiles, ReusedParentProfiles, NodeEdgeBindings, BatchedEdgeSteps, ReusedUpperNodes, UpperBoundarySeeds, ReusedLowerNodes, RecomputedLowerNodes, LowerBoundarySeeds, *IndexSamples);
	}
	OutError.Reset();
	if (Stage == EStage::None || Stage == EStage::Taken || InGeneration != Result.Generation)
	{
		OutError = TEXT("Invalid hydrology network generation or lifetime");
		return Failure(OutError);
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return Failure(OutError);
	}
	int32 DeadlineCheck = 0;
	FNodeEdges Edges;
	const auto IsInsidePendingRegion = [this](const int64 X, const int64 Y)
	{
		const int64 LocalX = X - int64(PendingRegion.X) * RegionSide;
		const int64 LocalY = Y - int64(PendingRegion.Y) * RegionSide;
		return LocalX >= 0 && LocalX < RegionSide && LocalY >= 0 && LocalY < RegionSide;
	};
	// 本节点内部边的原顺序和预算单位不变。首步已由外层扣除，批次不能跨过下次时限检查。
	const auto ReserveEdgeBatch = [&](const FNode& Node, const int32 StartSlot)
	{
		int32 Extra = FMath::Clamp(int32(Node.EdgeCount) - StartSlot - 1, 0, InWorkBudget);
		if (InDeadlineSeconds > 0.0)
		{
			Extra = FMath::Min(Extra, (32 - (DeadlineCheck & 31)) & 31);
			DeadlineCheck += Extra;
		}
		InWorkBudget -= Extra;
		return StartSlot + 1 + Extra;
	};
	while (InWorkBudget-- > 0)
	{
		if (InDeadlineSeconds > 0.0 && (DeadlineCheck++ & 31) == 0 && FPlatformTime::Seconds() >= InDeadlineSeconds) break;
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
			return Failure(OutError);
		}
		if (Stage == EStage::LoadRegion)
		{
			int32 Region = INDEX_NONE;
			const FVoxelHydrologyRegionGraph* Graph = nullptr;
			const auto Read = ReadRegion(PendingRegion, InReadRegion, Region, Graph, OutError);
			if (Read != EVoxelHydrologyClosureRead::Ready) return ReadFailure(Read, OutError);
			if (LoadCursor < Graph->Nodes.Num())
			{
				auto& Loaded = Regions[Region];
				if (Loaded.FirstNode == INDEX_NONE) Loaded.FirstNode = Nodes.Num();
				int32 Index = INDEX_NONE;
				if (!AppendNode(Region, LoadCursor, *Graph, Index, OutError)) return Failure(OutError);
				// 区域任一节点不满足同一偏移时，其后求解的内边使用坐标索引。
				if (int64(Loaded.FirstNode) + LoadCursor != Index) Loaded.bContiguousNodes = false;
				++LoadCursor;
				continue;
			}
			const int32* Target = ByCell.Find(Seed);
			if (!Target)
			{
				OutError = TEXT("Hydrology network seed has no retained regional node");
				return Failure(OutError);
			}
			TargetIndex = *Target;
			Cursor = 0;
			Frontier.Reset();
			bSolvingLower = true;
			const FRegion& Loaded = Regions[Region];
			bExtendUpperSpills = PreviousUpperNodeCount > 0 && Nodes.Num() > PreviousUpperNodeCount &&
				Loaded.bContiguousNodes && Loaded.FirstNode == PreviousUpperNodeCount;
			FirstLowerSpillBoundary = INDEX_NONE;
			Stage = EStage::ResetSolve;
		}
		else if (Stage == EStage::ResetSolve)
		{
			if (Cursor == Nodes.Num())
			{
				Cursor = 0;
				Current = INDEX_NONE;
				Slot = 0;
				Stage = bSolvingLower && bExtendUpperSpills ? EStage::RestoreLowerSpills : EStage::Spill;
				continue;
			}
			auto& Node = Nodes[Cursor];
			const bool bOldUpperNode = bExtendUpperSpills && Cursor < PreviousUpperNodeCount;
			// The upper solve uses exactly the same node set as the preceding lower solve.
			if (bSolvingLower)
			{
				Node.LowerProfileParentMask = 0;
				Node.bRetainedLowerSpill = false;
				if (!bExtendUpperSpills) Node.LowerSpillWitness = INDEX_NONE;
				static const FIntPoint Offsets[] = {FIntPoint(-1, 0), FIntPoint(1, 0), FIntPoint(0, -1), FIntPoint(0, 1)};
				// 求解的已加载节点只追加。已绑定的邻点与物理世界外边界在本次证明中永久确定。
				for (int32 Face = 0; Face < 4 && Node.UnknownFaces; ++Face)
				{
					const uint8 Mask = uint8(1u << Face);
					if (!(Node.UnknownFaces & Mask)) continue;
					const int64 X = int64(Node.Cell.X) + Offsets[Face].X;
					const int64 Y = int64(Node.Cell.Y) + Offsets[Face].Y;
					if (X < Minimum.X || Y < Minimum.Y || X > Maximum.X || Y > Maximum.Y)
					{
						Node.UnknownFaces &= ~Mask;
					continue;
					}
				// 扩区前已检查过旧节点的开放边界。只有本次追加的区域可能补齐这些邻点。
				if (bOldUpperNode && !IsInsidePendingRegion(X, Y)) continue;
				if (const int32* Neighbor = ByCell.Find(FIntPoint(int32(X), int32(Y))))
					{
						Node.AcrossFace[Face] = *Neighbor;
						Node.UnknownFaces &= ~Mask;
						if (bOldUpperNode && *Neighbor >= PreviousUpperNodeCount) Node.bNewUpperBoundary = true;
						// 跨区证书依赖整张已加载图的双向边界。在后续扩区中也保留已发现的不对称性。
						if (!(Nodes[*Neighbor].BoundaryFaces & (1u << (Face ^ 1)))) bReciprocalLowerFaces = false;
					}
				}
			}
			Node.Potential = {};
			Node.ParentCell = FIntPoint::ZeroValue;
			Node.bHasParent = false;
			Node.bIncluded = false;
			Node.ParentIndex = INDEX_NONE;
			Node.ParentSteps = 0;
			Node.StepsToReceiver = 0;
			Node.ReceiverFloorZ = MIN_int32;
			Node.ReceiverBlocker = INDEX_NONE;
			Node.ReceiverCaller = INDEX_NONE;
			Node.ReceiverState = 0;
			if (!bSolvingLower && bOldUpperNode)
			{
				// 已闭合的真实水源仍可到达旧节点。唯有经新增边的路径才可能降低旧溢流面。
				Node.Potential.SpillZ = Node.PreviousUpperSpillZ;
				if (Node.bNewUpperBoundary && Node.Potential.SpillZ != MAX_int32)
				{
					if (!Push({Cursor, Node.Potential.SpillZ, 0}, OutError)) return Failure(OutError);
					++UpperBoundarySeeds;
				}
				++ReusedUpperNodes;
			}
			else if (!(bSolvingLower && bExtendUpperSpills) && IsSolveRoot(Node))
			{
				if (!Push({Cursor, Node.IsReceiver() ? Node.WaterZ : Node.GroundZ, 0}, OutError))
				{
					return Failure(OutError);
				}
				Node.Potential.SpillZ = Node.IsReceiver() ? Node.WaterZ : Node.GroundZ;
				if (bSolvingLower) Node.LowerSpillWitness = Node.IsReceiver() ? PhysicalSpillWitness : Cursor;
			}
			++Cursor;
		}
		else if (Stage == EStage::RestoreLowerSpills)
		{
			if (Cursor == Nodes.Num())
			{
				Current = FirstLowerSpillBoundary;
				Slot = 0;
				Cursor = 0;
				Stage = Current == INDEX_NONE ? EStage::Spill : EStage::SeedLowerSpillBoundary;
				continue;
			}
			FNode& Node = Nodes[Cursor];
			const bool bOld = Cursor < PreviousUpperNodeCount;
			const int32 OldSpill = Node.LowerPotential.SpillZ;
			const int32 Witness = Node.LowerSpillWitness;
			const bool bHasPhysicalPath = Witness == PhysicalSpillWitness || OldSpill == Node.PreviousUpperSpillZ;
			const bool bBoundaryStillOpen = Witness >= 0 && Witness < PreviousUpperNodeCount && Nodes[Witness].UnknownFaces != 0;
			if (bReciprocalLowerFaces && bOld && OldSpill != MAX_int32 && (bHasPhysicalPath || bBoundaryStillOpen))
			{
				// 新路径首次回到旧图必须通过旧的乐观根，不能降低旧下界。有一条同高旧路径仍可达，故该溢流面恰好不变。
				Node.bRetainedLowerSpill = true;
				Node.Potential.SpillZ = OldSpill;
				if (bHasPhysicalPath) Node.LowerSpillWitness = PhysicalSpillWitness;
				++ReusedLowerNodes;
			}
			else
			{
				if (IsSolveRoot(Node))
				{
					const int32 Plane = Node.IsReceiver() ? Node.WaterZ : Node.GroundZ;
					if (!Push({Cursor, Plane, 0}, OutError)) return Failure(OutError);
					Node.Potential.SpillZ = Plane;
					Node.LowerSpillWitness = Node.IsReceiver() ? PhysicalSpillWitness : Cursor;
				}
				else
				{
					Node.LowerSpillWitness = INDEX_NONE;
					// 新区域的内部边只连新节点，因此只有它的边界和旧的失效节点可能邻接保留值。
					if (bReciprocalLowerFaces && (bOld || Node.BoundaryFaces))
					{
						Node.NextLowerSpillBoundary = FirstLowerSpillBoundary;
						FirstLowerSpillBoundary = Cursor;
					}
				}
				++RecomputedLowerNodes;
			}
			++Cursor;
		}
		else if (Stage == EStage::SeedLowerSpillBoundary)
		{
			FNode& Node = Nodes[Current];
			FConnection Connection;
			const auto Read = ReadConnection<EStage::Spill>(Node, Slot, InReadRegion, Edges, Connection, OutError);
			if (Read != EVoxelHydrologyClosureRead::Ready) return ReadFailure(Read, OutError);
			if (Connection.bAtEnd)
			{
				if (Node.Potential.SpillZ != MAX_int32)
				{
					if (!Push({Current, Node.Potential.SpillZ, 0}, OutError)) return Failure(OutError);
					++LowerBoundarySeeds;
				}
				Current = Node.NextLowerSpillBoundary;
				Slot = 0;
				if (Current == INDEX_NONE) Stage = EStage::Spill;
				continue;
			}
			if (Connection.Neighbor != INDEX_NONE)
			{
				const FNode& Other = Nodes[Connection.Neighbor];
				if (Other.bRetainedLowerSpill)
				{
					const int32 Plane = FMath::Max(Other.Potential.SpillZ, Connection.BarrierZ);
					if (Plane < Node.Potential.SpillZ)
					{
						Node.Potential.SpillZ = Plane;
						Node.LowerSpillWitness = Other.LowerSpillWitness;
					}
				}
			}
			++Slot;
		}
		else if (Stage == EStage::Spill || Stage == EStage::Plateaus)
		{
			const bool bPlateaus = Stage == EStage::Plateaus;
			if (Current == INDEX_NONE)
			{
				if (Frontier.IsEmpty())
				{
					if (!bPlateaus && !bSolvingLower) PreviousUpperNodeCount = Nodes.Num();
					Cursor = 0;
					Slot = 0;
					Stage = bPlateaus ? EStage::Parents : EStage::Anchors;
					continue;
				}
				ActiveEvent = Pop();
				const auto& Potential = Nodes[ActiveEvent.Index].Potential;
				if (ActiveEvent.Plane != Potential.SpillZ || (bPlateaus && ActiveEvent.Distance != Potential.PlateauDistance))
				{
					continue;
				}
				Current = ActiveEvent.Index;
				Slot = 0;
			}
			const FNode& Node = Nodes[Current];
			const int32 EndSlot = ReserveEdgeBatch(Node, Slot);
			do
			{
				FConnection Connection;
				const auto Read = bPlateaus ? ReadConnection<EStage::Plateaus>(Node, Slot, InReadRegion, Edges, Connection, OutError) :
					ReadConnection<EStage::Spill>(Node, Slot, InReadRegion, Edges, Connection, OutError);
				if (Read != EVoxelHydrologyClosureRead::Ready)
				{
					return ReadFailure(Read, OutError);
				}
				if (Connection.bAtEnd)
				{
					Current = INDEX_NONE;
					break;
				}
				if (Connection.Neighbor != INDEX_NONE)
				{
					FNode& Other = Nodes[Connection.Neighbor];
					if (!IsSolveRoot(Other))
					{
						if (!bPlateaus)
						{
							const int32 Plane = FMath::Max(ActiveEvent.Plane, Connection.BarrierZ);
							if (Plane < Other.Potential.SpillZ)
							{
								if (!Push({Connection.Neighbor, Plane, 0}, OutError))
								{
									return Failure(OutError);
								}
								Other.Potential.SpillZ = Plane;
								if (bSolvingLower) Other.LowerSpillWitness = Node.LowerSpillWitness;
							}
						}
						else if (Other.Potential.SpillZ == ActiveEvent.Plane && Connection.BarrierZ <= ActiveEvent.Plane)
						{
							if (ActiveEvent.Distance > MAX_int64 - Connection.Steps)
							{
								OutError = TEXT("Oversized: hydrology network plateau distance");
								return Failure(OutError);
							}
							const int64 Distance = ActiveEvent.Distance + Connection.Steps;
							if (Distance < Other.Potential.PlateauDistance)
							{
								if (!Push({Connection.Neighbor, ActiveEvent.Plane, Distance}, OutError))
								{
									return Failure(OutError);
								}
								Other.Potential.PlateauDistance = Distance;
							}
						}
					}
				}
				++Slot;
				if (Slot >= EndSlot) break;
				if (InCancel && InCancel->Load())
				{
					OutError = TEXT("Canceled");
					return EVoxelHydrologyNetworkStep::Canceled;
				}
				++BatchedEdgeSteps;
			} while (true);
		}
		else if (Stage == EStage::Anchors || Stage == EStage::Parents)
		{
			const bool bParents = Stage == EStage::Parents;
			if (Cursor == Nodes.Num())
			{
				Current = INDEX_NONE;
				Stage = bParents ? (bSolvingLower ? EStage::SaveLower : EStage::Certify) : EStage::Plateaus;
				Cursor = 0;
				continue;
			}
			FNode& Node = Nodes[Cursor];
			if (!bParents && !bSolvingLower && Slot == 0)
			{
				Node.PreviousUpperSpillZ = Node.Potential.SpillZ;
				Node.bNewUpperBoundary = false;
			}
			if (Node.Potential.SpillZ == MAX_int32)
			{
				++Cursor;
				Slot = 0;
				continue;
			}
			if (bParents && Node.Potential.PlateauDistance == MAX_int64)
			{
				OutError = TEXT("Hydrology network contains an unresolved bounded plateau");
				return Failure(OutError);
			}
			if (IsSolveRoot(Node))
			{
				if (!bParents)
				{
					if (!Push({Cursor, Node.Potential.SpillZ, 0}, OutError)) return Failure(OutError);
					Node.Potential.PlateauDistance = 0;
				}
				++Cursor;
				Slot = 0;
				continue;
			}
			const int32 EndSlot = ReserveEdgeBatch(Node, Slot);
			do
			{
				FConnection Connection;
				const auto Read = bParents ? ReadConnection<EStage::Parents>(Node, Slot, InReadRegion, Edges, Connection, OutError) :
					ReadConnection<EStage::Anchors>(Node, Slot, InReadRegion, Edges, Connection, OutError);
				if (Read != EVoxelHydrologyClosureRead::Ready)
				{
					return ReadFailure(Read, OutError);
				}
				if (Connection.bAtEnd)
				{
					if (bParents && !Node.bHasParent)
					{
						OutError = TEXT("Hydrology network dry node has no descending parent");
						return Failure(OutError);
					}
					if (!bParents && Node.Potential.PlateauDistance != MAX_int64 &&
						!Push({Cursor, Node.Potential.SpillZ, Node.Potential.PlateauDistance}, OutError))
					{
						return Failure(OutError);
					}
					++Cursor;
					Slot = 0;
					break;
				}
				if (Connection.Neighbor != INDEX_NONE && Connection.BarrierZ <= Node.Potential.SpillZ)
				{
					const FNode& Other = Nodes[Connection.Neighbor];
					if (!bParents && Other.Potential.SpillZ < Node.Potential.SpillZ)
					{
						Node.Potential.PlateauDistance = FMath::Min<int64>(Node.Potential.PlateauDistance, Connection.LastBarrierDistance);
					}
					else if (bParents)
					{
						const bool bProfile = Connection.Steps > 1;
						const uint8 Mask = uint8(1u << Slot);
						bool bEligible;
						// 同一图的压缩边只依赖两端势值。未知边界在下界是根，未曾判定过父边。
						if (!bSolvingLower && bProfile && !Node.UnknownFaces &&
							Node.Potential == Node.LowerPotential && Other.Potential == Other.LowerPotential)
						{
							bEligible = (Node.LowerProfileParentMask & Mask) != 0;
							++ReusedParentProfiles;
						}
						else
						{
							FVoxelHydrologyRegionPotential NeighborPotential;
							if (!ResolveNeighborPotential(Node, Connection, Edges, NeighborPotential, OutError)) return Failure(OutError);
							bEligible = NeighborPotential.SpillZ < Node.Potential.SpillZ ||
								(NeighborPotential.SpillZ == Node.Potential.SpillZ && NeighborPotential.PlateauDistance < MAX_int64 &&
								NeighborPotential.PlateauDistance + 1 == Node.Potential.PlateauDistance);
							if (bProfile)
							{
								++ResolvedParentProfiles;
								if (bSolvingLower && bEligible) Node.LowerProfileParentMask |= Mask;
							}
						}
						if (bEligible && (!Node.bHasParent || HydrologyNetworkCellLess(Connection.FirstStep, Node.ParentCell)))
						{
							Node.ParentCell = Connection.FirstStep;
							Node.ParentIndex = Connection.Neighbor;
							Node.ParentSteps = Connection.Steps;
							Node.bHasParent = true;
						}
					}
				}
				++Slot;
				if (Slot >= EndSlot) break;
				if (InCancel && InCancel->Load())
				{
					OutError = TEXT("Canceled");
					return EVoxelHydrologyNetworkStep::Canceled;
				}
				++BatchedEdgeSteps;
			} while (true);
		}
		else if (Stage == EStage::SaveLower)
		{
			if (Cursor == Nodes.Num())
			{
				Cursor = 0;
				Frontier.Reset();
				bSolvingLower = false;
				Stage = EStage::ResetSolve;
				continue;
			}
			auto& Node = Nodes[Cursor++];
			Node.LowerPotential = Node.Potential;
			Node.LowerParentCell = Node.ParentCell;
			Node.LowerParentIndex = Node.bHasParent ? Node.ParentIndex : INDEX_NONE;
		}
		else if (Stage == EStage::Certify)
		{
			if (Cursor == 0)
			{
				IncludedCount = 0;
				if (bEntireRegion) TargetIndex = INDEX_NONE;
			}
			if (Cursor < Nodes.Num())
			{
				auto& Node = Nodes[Cursor++];
				// 未知边界在 lower 中仅作最乐观的地面锚点；upper 只来自真实湿根。
				// 势值及最小父方向两端一致时，任意合法境外延伸都不能改变该控制。
				Node.bIncluded = Node.Potential.SpillZ != MAX_int32 && Node.Potential == Node.LowerPotential &&
					Node.bHasParent == (Node.LowerParentIndex != INDEX_NONE) &&
					(!Node.bHasParent || Node.ParentCell == Node.LowerParentCell);
				IncludedCount += Node.bIncluded;
				if (bEntireRegion && Node.Region == 0 && !Node.bIncluded && TargetIndex == INDEX_NONE) TargetIndex = Cursor - 1;
				continue;
			}
			if (bEntireRegion ? TargetIndex == INDEX_NONE : Nodes[TargetIndex].bIncluded)
			{
				if (!VoxelGenerationAllocation::RetainArray(Result.Cells, IncludedCount, OutError)) return Failure(OutError);
				Result.Threshold = Nodes[ByCell.FindChecked(Seed)].Potential.SpillZ;
				Cursor = 0;
				Current = INDEX_NONE;
				Stage = EStage::ReceiverProof;
				continue;
			}
			if (Nodes[TargetIndex].LowerPotential.SpillZ == MAX_int32)
			{
				OutError = TEXT("Hydrology network component has no physical wet receiver");
				return EVoxelHydrologyNetworkStep::NoReceiver;
			}
			++DirectionProofExpansions;
			Current = TargetIndex;
			TraceSteps = 0;
			Stage = EStage::TraceBoundary;
		}
		else if (Stage == EStage::TraceBoundary)
		{
			const auto& Node = Nodes[Current];
			if (Node.LowerParentIndex == INDEX_NONE)
			{
				if (!Node.IsReceiver() && Node.UnknownFaces)
				{
					static const FIntPoint Offsets[] = {FIntPoint(-1, 0), FIntPoint(1, 0), FIntPoint(0, -1), FIntPoint(0, 1)};
					for (int32 Face = 0; Face < 4; ++Face)
					{
						if (!(Node.UnknownFaces & (1 << Face))) continue;
						const FIntPoint Other = Node.Cell + Offsets[Face];
						PendingRegion = FIntPoint(VoxelGeneration::FloorDivide(Other.X, RegionSide), VoxelGeneration::FloorDivide(Other.Y, RegionSide));
						LoadCursor = 0;
						Stage = EStage::LoadRegion;
						break;
					}
					continue;
				}
				OutError = TEXT("Hydrology network unresolved proof has no optimistic boundary dependency");
				return Failure(OutError);
			}
			// 下界已选定的父节点在同一轮证明中保持有效，跨区追溯直接沿该边查找真正缺失的区域。
			if (Node.LowerParentIndex < 0 || Node.LowerParentIndex >= Nodes.Num() || ++TraceSteps >= Nodes.Num())
			{
				OutError = TEXT("Hydrology network bounded proof dependency is invalid or cyclic");
				return Failure(OutError);
			}
			Current = Node.LowerParentIndex;
		}
		else if (Stage == EStage::ReceiverProof)
		{
			// Follow only certified parents in the existing proof graph. An uncertified
			// downstream node must expand the proof, never become an invented outlet.
			if (Current == INDEX_NONE)
			{
				if (Cursor == Nodes.Num())
				{
					Cursor = 0;
					Stage = EStage::ReceiverValidate;
					continue;
				}
				Current = Cursor++;
			}
			auto& Node = Nodes[Current];
			if (Node.ReceiverState == 0)
			{
				if (!Node.bIncluded)
				{
					Node.ReceiverBlocker = Current;
					Node.ReceiverState = 2;
				}
				else if (Node.IsReceiver())
				{
					Node.ReceiverFloorZ = Node.WaterZ;
					Node.ReceiverState = 2;
				}
				else
				{
					if (!Node.bHasParent || Node.ParentIndex == INDEX_NONE || Nodes[Node.ParentIndex].ReceiverState == 1)
					{
						OutError = TEXT("Hydrology network receiver proof has an invalid or cyclic parent");
						return Failure(OutError);
					}
					Node.ReceiverState = 1;
					if (Nodes[Node.ParentIndex].ReceiverState == 0)
					{
						Nodes[Node.ParentIndex].ReceiverCaller = Current;
						Current = Node.ParentIndex;
						continue;
					}
				}
			}
			if (Node.ReceiverState == 1)
			{
				const auto& Parent = Nodes[Node.ParentIndex];
				check(Parent.ReceiverState == 2);
				Node.ReceiverFloorZ = Parent.ReceiverFloorZ;
				Node.ReceiverBlocker = Parent.ReceiverBlocker;
				if (Parent.ReceiverBlocker == INDEX_NONE)
				{
					if (!Node.ParentSteps || Parent.StepsToReceiver > MAX_int64 - Node.ParentSteps)
					{
						OutError = TEXT("Oversized or empty hydrology downstream path");
						return Failure(OutError);
					}
					Node.StepsToReceiver = Parent.StepsToReceiver + Node.ParentSteps;
				}
				Node.ReceiverState = 2;
			}
			Current = Node.ReceiverCaller;
			Node.ReceiverCaller = INDEX_NONE;
		}
		else if (Stage == EStage::ReceiverValidate)
		{
			if (Cursor == Nodes.Num())
			{
				Cursor = 0;
				Stage = EStage::Emit;
				continue;
			}
			const int32 Index = Cursor++;
			const auto& Node = Nodes[Index];
			if ((bEntireRegion ? Node.Region == 0 : Node.Cell == Seed) && Node.ReceiverFloorZ == MIN_int32)
			{
				if (Node.ReceiverBlocker == INDEX_NONE)
				{
					OutError = TEXT("Hydrology network receiver proof has no unresolved dependency");
					return Failure(OutError);
				}
				++ReceiverProofExpansions;
				TargetIndex = Node.ReceiverBlocker;
				Current = TargetIndex;
				TraceSteps = 0;
				Stage = EStage::TraceBoundary;
			}
		}
		else if (Stage == EStage::Emit)
		{
			if (Cursor == Nodes.Num())
			{
				SortRoot = Result.Cells.Num() / 2 - 1;
				SortEnd = Result.Cells.Num() - 1;
				Stage = EStage::Sort;
				continue;
			}
			const auto& Node = Nodes[Cursor++];
			if (Node.bIncluded && Node.ReceiverFloorZ != MIN_int32)
			{
				Result.Cells.Add({Node.Cell, Node.Potential, Node.ParentCell, Node.bHasParent, Node.ReceiverFloorZ, Node.StepsToReceiver});
			}
		}
		else if (Stage == EStage::Sort)
		{
			if (SortRoot >= 0)
			{
				SiftResult(SortRoot--, SortEnd);
			}
			else if (SortEnd > 0)
			{
				Swap(Result.Cells[0], Result.Cells[SortEnd]);
				SiftResult(0, --SortEnd);
			}
			else
			{
				Result.Fingerprint = VoxelGeneration::Mix(Result.Generation ^ Result.InputFingerprint ^ uint64(uint32(Result.Threshold)));
				Cursor = 0;
				Stage = EStage::Hash;
			}
		}
		else if (Stage == EStage::Hash)
		{
			if (Cursor < Result.Cells.Num())
			{
				const auto& Cell = Result.Cells[Cursor++];
				Result.Fingerprint = VoxelGeneration::Mix(Result.Fingerprint ^ ((uint64(uint32(Cell.Cell.X)) << 32) | uint32(Cell.Cell.Y)));
				Result.Fingerprint = VoxelGeneration::Mix(Result.Fingerprint ^ uint64(uint32(Cell.Potential.SpillZ)) ^ uint64(Cell.Potential.PlateauDistance));
				Result.Fingerprint = VoxelGeneration::Mix(Result.Fingerprint ^ uint32(Cell.ReceiverFloorZ));
				Result.Fingerprint = VoxelGeneration::Mix(Result.Fingerprint ^ uint64(Cell.StepsToReceiver));
				Result.Fingerprint = VoxelGeneration::Mix(Result.Fingerprint ^ ((uint64(uint32(Cell.ParentCell.X)) << 32) | uint32(Cell.ParentCell.Y)) ^ uint64(Cell.bHasParent));
				continue;
			}
			if (!Result.Fingerprint)
			{
				Result.Fingerprint = 1;
			}
			FreeScratch();
			Stage = EStage::Ready;
		}
		else if (Stage == EStage::Ready)
		{
			return EVoxelHydrologyNetworkStep::Ready;
		}
	}
	return Stage == EStage::Ready ? EVoxelHydrologyNetworkStep::Ready : EVoxelHydrologyNetworkStep::Yielded;
}

void FVoxelHydrologyNetworkSearch::SiftResult(int32 InRoot, const int32 InEnd)
{
	while (int64(InRoot) * 2 + 1 <= InEnd)
	{
		int32 Child = InRoot * 2 + 1;
		if (Child < InEnd && HydrologyNetworkCellLess(Result.Cells[Child].Cell, Result.Cells[Child + 1].Cell))
		{
			++Child;
		}
		if (!HydrologyNetworkCellLess(Result.Cells[InRoot].Cell, Result.Cells[Child].Cell))
		{
			break;
		}
		Swap(Result.Cells[InRoot], Result.Cells[Child]);
		InRoot = Child;
	}
}

void FVoxelHydrologyNetworkSearch::FreeScratch()
{
	// 小图可能在首次借图的同一片完成。这里释放所有区域后，退出时无需再遍历借用链。
	FirstSliceRegion = INDEX_NONE;
	Nodes.FreeBacking();
	VoxelGenerationAllocation::FreeRetainedArray(Regions);
	VoxelGenerationAllocation::FreeRetainedMap(ByCell);
	VoxelGenerationAllocation::FreeRetainedMap(ByRegion);
	VoxelGenerationAllocation::FreeRetainedArray(Frontier);
	CellMapCapacity = 0;
	RegionMapCapacity = 0;
}

const FVoxelHydrologyNetworkResult& FVoxelHydrologyNetworkSearch::GetResult() const
{
	check(Stage == EStage::Ready);
	return Result;
}

FVoxelHydrologyNetworkResult FVoxelHydrologyNetworkSearch::TakeResult()
{
	check(Stage == EStage::Ready);
	Stage = EStage::Taken;
	return MoveTemp(Result);
}

uint64 FVoxelHydrologyNetworkSearch::GetAllocatedBytes() const
{
	return Result.GetAllocatedBytes() + Nodes.GetAllocatedBytes() + VoxelGenerationAllocation::AllocatedBytes(Regions) +
		VoxelGenerationAllocation::AllocatedBytes(ByCell) + VoxelGenerationAllocation::AllocatedBytes(ByRegion) +
		VoxelGenerationAllocation::AllocatedBytes(Frontier);
}

int32 FVoxelHydrologyNetworkSearch::GetNodeCount() const
{
	return Nodes.Num();
}

int32 FVoxelHydrologyNetworkSearch::GetRegionCount() const
{
	return Regions.Num();
}
