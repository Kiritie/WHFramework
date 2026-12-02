#include "Voxel/Generation/Hydrology/VoxelHydrology.h"

#include "Algo/AnyOf.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Task/VoxelTerrainParallel.h"
#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/Terrain/VoxelTerrainNoiseBatch.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationRecipe.h"

#include <atomic>

namespace
{
    TRACE_DECLARE_ATOMIC_INT_COUNTER(HydrologyHeightNoiseSamples, TEXT("Voxel/Hydrology/Height Noise Samples"));
    TRACE_DECLARE_ATOMIC_INT_COUNTER(HydrologyHeightNoiseLatticeLoads, TEXT("Voxel/Hydrology/Height Noise Lattice Loads"));
    TRACE_DECLARE_ATOMIC_INT_COUNTER(HydrologyHeightReusedCells, TEXT("Voxel/Hydrology/Height Reused Cells"));

    int32 NextHydrologyCapacity(const int32 InRequired, const int32 InCapacity)
    {
        return int32(FMath::Min<int64>(MAX_int32,
            FMath::Max<int64>(InRequired, FMath::Max<int64>(4, int64(InCapacity) * 2))));
    }

    bool GetWorldHydrologyCore(const FVoxelHydrologyRegionKey& InKey, const FVoxelGenerationSettings& Settings,
        FInt64Vector2& OutMin, FInt64Vector2& OutMax)
    {
        if (Settings.HydrologyRegionSide <= 0 || Settings.HydrologyCellSize <= 0) return false;
        const int64 DomainMin = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, Settings.HydrologyCellSize);
        const int64 DomainMax = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, Settings.HydrologyCellSize) + 1;
        const FInt64Vector2 Min(int64(InKey.Coordinate.X) * Settings.HydrologyRegionSide,
            int64(InKey.Coordinate.Y) * Settings.HydrologyRegionSide);
        const FInt64Vector2 ClippedMin(FMath::Max(Min.X, DomainMin), FMath::Max(Min.Y, DomainMin));
        const FInt64Vector2 ClippedMax(FMath::Min(Min.X + Settings.HydrologyRegionSide, DomainMax),
            FMath::Min(Min.Y + Settings.HydrologyRegionSide, DomainMax));
        if (ClippedMin.X >= ClippedMax.X || ClippedMin.Y >= ClippedMax.Y) return false;
        OutMin = ClippedMin;
        OutMax = ClippedMax;
        return true;
    }

    constexpr int32 HydrologyMinPlane = -32768;
    constexpr int32 HydrologyMaxPlane = 32768;

    struct FResolvedRiverSize
    {
        int32 BedHalfWidth = 1;
        int32 WaterHalfWidth = 1;
        int32 BankWidth = 1;
        int32 ShoreWidth = 1;
        int32 Depth = 1;
    };

    FResolvedRiverSize ResolveRiverSize(const uint64 InAccumulation,
        const FVoxelGenerationSettings& InSettings)
    {
        const uint64 Threshold = FMath::Max<uint64>(1,
            InSettings.RiverSourceAccumulation);
        const uint64 Relative = FMath::Max<uint64>(1,
            InAccumulation / Threshold);
        const int32 GrowthLevel = FMath::Clamp(
            static_cast<int32>(FMath::FloorLog2(
                static_cast<uint32>(FMath::Min<uint64>(Relative, MAX_uint32)))),
            0, InSettings.RiverMaxGrowthLevels);
        FResolvedRiverSize Result;
        Result.BedHalfWidth = InSettings.RiverBaseHalfWidth +
            GrowthLevel * InSettings.RiverWidthGrowthPerLevel;
        Result.WaterHalfWidth = Result.BedHalfWidth;
        Result.BankWidth = InSettings.RiverBankWidth;
        Result.ShoreWidth = FMath::Max(Result.BankWidth + 1,
            InSettings.RiverShoreWidth);
        Result.Depth = InSettings.RiverBaseDepth +
            GrowthLevel * InSettings.RiverDepthGrowthPerLevel;
        return Result;
    }

    constexpr int32 HydrologyDirectionX[4] =
    {
        1,
        -1,
        0,
        0
    };

    constexpr int32 HydrologyDirectionY[4] =
    {
        0,
        0,
        1,
        -1
    };

    bool IsCanceled(
        const TAtomic<bool>* InCancel)
    {
        return InCancel &&
            InCancel->Load();
    }

    bool ValidateGridCount(
        int32 InWidth,
        int32 InHeight,
        int32& OutCount)
    {
        if (InWidth < 3 ||
            InHeight < 3 ||
            InWidth > 4096 ||
            InHeight > 4096)
        {
            return false;
        }

        const int64 Count =
            static_cast<int64>(InWidth) *
            static_cast<int64>(InHeight);

        if (Count <= 0 ||
            Count > MAX_int32)
        {
            return false;
        }

        OutCount =
            static_cast<int32>(Count);

        return true;
    }

    bool TryGetNeighbor(
        uint32 InIndex,
        uint8 InFace,
        int32 InWidth,
        int32 InHeight,
        uint32& OutNeighbor)
    {
        if (InFace >= 4)
        {
            return false;
        }

        const int32 CurrentX =
            static_cast<int32>(InIndex %
                static_cast<uint32>(InWidth));

        const int32 CurrentY =
            static_cast<int32>(InIndex /
                static_cast<uint32>(InWidth));

        const int32 NeighborX =
            CurrentX +
            HydrologyDirectionX[InFace];

        const int32 NeighborY =
            CurrentY +
            HydrologyDirectionY[InFace];

        if (NeighborX < 0 ||
            NeighborY < 0 ||
            NeighborX >= InWidth ||
            NeighborY >= InHeight)
        {
            return false;
        }

        OutNeighbor =
            static_cast<uint32>(
                NeighborX +
                NeighborY *
                InWidth);

        return true;
    }

    struct FHydrologyHeapEntry
    {
        int32 SpillPlane = 0;
        uint32 Index = 0;
        bool operator<(const FHydrologyHeapEntry& Other) const
        {
            // The grid origin is fixed. Row-major index orders valid cells by world Y and then world X.
            return SpillPlane != Other.SpillPlane ? SpillPlane < Other.SpillPlane : Index < Other.Index;
        }
    };

    struct FHydrologyDrainageView
    {
        FIntPoint WorldMinCell;
        int32 Width;
        int32 Height;
        TConstArrayView<int32> GroundPlane;
        TConstArrayView<uint32> RainWeight;
        TConstArrayView<uint8> Allowed;
        const TMap<uint32, int32>& Outlets;
    };

    bool IsOwnedLakeSink(const FVoxelHydrologyGrid& InGrid, const uint32 InSink, const int32 RegionSide,
        const FVoxelHydrologyRegionKey& InOwner)
    {
        if (InGrid.OceanOutlets.Contains(InSink)) return false;
        const FIntPoint Cell = InGrid.ToWorldHydrologyCell(InSink);
        return VoxelGeneration::FloorDivide(Cell.X, RegionSide) == InOwner.Coordinate.X &&
            VoxelGeneration::FloorDivide(Cell.Y, RegionSide) == InOwner.Coordinate.Y;
    }

    int32 SmoothQ16(
        int32 InAlphaQ16)
    {
        const int64 X =
            FMath::Clamp(
                InAlphaQ16,
                0,
                65536);

        const int64 X2 =
            X * X /
            65536;

        const int64 X3 =
            X2 * X /
            65536;

        return static_cast<int32>(
            3 * X2 -
            2 * X3);
    }
}

template<bool bCollectRunoff>
static bool BuildHydrologyDrainage(
    const FHydrologyDrainageView& InInput,
    FVoxelDrainageResult& OutResult,
    FString& OutError,
    const TAtomic<bool>* InCancel)
{
    if (IsCanceled(InCancel))
    {
        OutError = TEXT("Canceled");
        return false;
    }

    int32 Count = 0;

    if (!ValidateGridCount(
            InInput.Width,
            InInput.Height,
            Count) ||
        InInput.GroundPlane.Num() != Count ||
        InInput.RainWeight.Num() != Count ||
        InInput.Allowed.Num() != Count ||
        int64(InInput.WorldMinCell.X) + InInput.Width > VoxelGeneration::WorldCellMaxExclusive ||
        int64(InInput.WorldMinCell.Y) + InInput.Height > VoxelGeneration::WorldCellMaxExclusive ||
        InInput.Outlets.IsEmpty())
    {
        OutError =
            TEXT("Invalid drainage arrays/outlets");

        return false;
    }

    constexpr int32 MaximumRanges = 16;
    constexpr int32 CellsPerRange = 16384;
    const int32 RangeCount = FMath::Min(MaximumRanges, FMath::DivideAndRoundUp(Count, CellsPerRange));
    int32 AllowedByRange[MaximumRanges]{};
    VoxelTerrainParallel::ForRanges(RangeCount, 1, [&](int32 First, int32 Last)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyDrainageValidateRanges);
        for (int32 Range = First; Range < Last; ++Range)
        {
            const int32 Begin = int32(int64(Count) * Range / RangeCount);
            const int32 End = int32(int64(Count) * (Range + 1) / RangeCount);
            int32 Allowed = 0;
            for (int32 Index = Begin; Index < End; ++Index)
            {
                if ((Index & 1023) == 0 && IsCanceled(InCancel)) return;
                if (InInput.GroundPlane[Index] < HydrologyMinPlane || InInput.GroundPlane[Index] > HydrologyMaxPlane ||
                    InInput.RainWeight[Index] > 10000 || InInput.Allowed[Index] > 1)
                {
                    Allowed = INDEX_NONE;
                    break;
                }
                Allowed += InInput.Allowed[Index];
            }
            AllowedByRange[Range] = Allowed;
        }
    });
    if (IsCanceled(InCancel)) { OutError = TEXT("Canceled"); return false; }
    int32 AllowedCount = 0;
    for (int32 Range = 0; Range < RangeCount; ++Range)
    {
        if (AllowedByRange[Range] == INDEX_NONE) { OutError = TEXT("Drainage value outside bounds"); return false; }
        AllowedCount += AllowedByRange[Range];
    }

    FVoxelDrainageResult Result;
    ON_SCOPE_EXIT
    {
        VoxelGenerationAllocation::FreeRetainedArray(Result.SpillPlane);
        VoxelGenerationAllocation::FreeRetainedArray(Result.Parent);
        VoxelGenerationAllocation::FreeRetainedArray(Result.Accumulation);
        VoxelGenerationAllocation::FreeRetainedArray(Result.SettledOrder);
    };
    if (!VoxelGenerationAllocation::RetainArray(Result.Parent, Count, OutError)) return false;
    constexpr int32 Unreached = -2;
    Result.Parent.Init(Unreached, Count);
    if constexpr (bCollectRunoff)
    {
        if (!VoxelGenerationAllocation::RetainArray(Result.SpillPlane, Count, OutError) ||
            !VoxelGenerationAllocation::RetainArray(Result.Accumulation, Count, OutError) ||
            !VoxelGenerationAllocation::RetainArray(Result.SettledOrder, Count, OutError)) return false;
        Result.SpillPlane.Init(MAX_int32, Count);
        Result.Accumulation.Init(0, Count);
    }

    FVoxelGenerationWorkspace Workspace;
    TArray<FHydrologyHeapEntry> Heap;
    if (!Workspace.ReserveArray(Heap, InInput.Outlets.Num(), OutError)) return false;
    for (const auto& Outlet : InInput.Outlets)
    {
        if ((Heap.Num() & 1023) == 0 && IsCanceled(InCancel)) { OutError = TEXT("Canceled"); return false; }
        const uint32 Index = Outlet.Key;
        if (Index >= uint32(Count) || !InInput.Allowed[Index] || Outlet.Value < HydrologyMinPlane || Outlet.Value > HydrologyMaxPlane)
        {
            OutError = TEXT("Invalid outlet");
            return false;
        }
        const int32 Plane = FMath::Max(InInput.GroundPlane[Index], Outlet.Value);
        Result.Parent[Index] = INDEX_NONE;
        if constexpr (bCollectRunoff) Result.SpillPlane[Index] = Plane;
        Heap.Add({Plane, Index});
    }
    // All outlets are unique and enter together. The heap has a total ordering independently of map iteration.
    Heap.Heapify();

    int32 Reached = Heap.Num();
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyDrainageFlood);
        const uint32 Width = uint32(InInput.Width);
        const bool bAllAllowed = AllowedCount == Count;
        while (!Heap.IsEmpty())
        {
            if (IsCanceled(InCancel)) { OutError = TEXT("Canceled"); return false; }
            FHydrologyHeapEntry Entry;
            Heap.HeapPop(Entry, EAllowShrinking::No);
            const uint32 Index = Entry.Index;
            if constexpr (bCollectRunoff)
            {
                Result.SettledOrder.Add(Index);
                Result.Accumulation[Index] = InInput.RainWeight[Index];
            }
            const uint32 X = Index % Width;
            uint32 Neighbors[4];
            int32 Length = 0;
            if (X + 1 < Width) Neighbors[Length++] = Index + 1;
            if (X > 0) Neighbors[Length++] = Index - 1;
            if (Index < uint32(Count) - Width) Neighbors[Length++] = Index + Width;
            if (Index >= Width) Neighbors[Length++] = Index - Width;
            for (int32 Face = 0; Face < Length; ++Face)
            {
                const uint32 Next = Neighbors[Face];
                if (Result.Parent[Next] != Unreached || (!bAllAllowed && !InInput.Allowed[Next])) continue;
                // Popped planes never decrease, and entry into this cell costs max(plane, the same ground).
                // Its first predecessor already minimizes that value and is the original equal-plane winner.
                const int32 Plane = FMath::Max(Entry.SpillPlane, InInput.GroundPlane[Next]);
                if (Heap.Num() == Heap.Max() && !Workspace.ReserveArray(Heap,
                    NextHydrologyCapacity(Heap.Num() + 1, Heap.Max()), OutError)) return false;
                Heap.HeapPush(FHydrologyHeapEntry{Plane, Next});
                Result.Parent[Next] = int32(Index);
                if constexpr (bCollectRunoff) Result.SpillPlane[Next] = Plane;
                ++Reached;
            }
        }
    }
    if (Reached != AllowedCount)
    {
        OutError = TEXT("Allowed drainage component has no certified outlet");
        return false;
    }

    if constexpr (bCollectRunoff)
    {
        for (int32 OrderIndex = Result.SettledOrder.Num() - 1; OrderIndex >= 0; --OrderIndex)
        {
            const uint32 Index = Result.SettledOrder[OrderIndex];
            const int32 Parent = Result.Parent[Index];
            if (Parent >= 0) Result.Accumulation[Parent] += Result.Accumulation[Index];
        }
    }

    VoxelGenerationAllocation::FreeRetainedArray(OutResult.SpillPlane);
    VoxelGenerationAllocation::FreeRetainedArray(OutResult.Parent);
    VoxelGenerationAllocation::FreeRetainedArray(OutResult.Accumulation);
    VoxelGenerationAllocation::FreeRetainedArray(OutResult.SettledOrder);
    OutResult =
        MoveTemp(Result);

    OutError.Reset();
    return true;
}

bool VoxelHydrology::BuildDrainage(const FVoxelDrainageInput& InInput, FVoxelDrainageResult& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel)
{
    const FHydrologyDrainageView View{InInput.WorldMinCell, InInput.Width, InInput.Height,
        InInput.GroundPlane, InInput.RainWeight, InInput.Allowed, InInput.Outlets};
    return BuildHydrologyDrainage<true>(View, OutResult, OutError, InCancel);
}

bool VoxelHydrology::TraceDrainage(
    const FVoxelDrainageInput& InInput,
    const FVoxelDrainageResult& InResult,
    uint32 InSource,
    int32 InRouteBudget,
    TArray<uint32>& OutPath,
    FString& OutError,
    FVoxelGenerationWorkspace* InOutputWorkspace)
{
    int32 Count = 0;

    if (!ValidateGridCount(
            InInput.Width,
            InInput.Height,
            Count) ||
        InSource >=
            static_cast<uint32>(Count) ||
        InInput.Allowed.Num() != Count ||
        InInput.Allowed[InSource] == 0 ||
        InResult.Parent.Num() != Count ||
        InResult.SpillPlane.Num() != Count ||
        InRouteBudget <= 0)
    {
        OutError =
            TEXT("Invalid route request");

        return false;
    }

    TArray<uint32> Path;
    const int32 PathCapacity = FMath::Min(InRouteBudget, Count);
    if (!(InOutputWorkspace ? InOutputWorkspace->ReserveArray(Path, PathCapacity, OutError) :
        VoxelGenerationAllocation::RetainArray(Path, PathCapacity, OutError)))
    {
        return false;
    }

    FVoxelGenerationWorkspace Workspace;
    TArray<uint8> Seen;
    if (!Workspace.ReserveArray(Seen, Count, OutError))
    {
        return false;
    }
    Seen.Init(
        0,
        Count);

    uint32 Index =
        InSource;

    while (true)
    {
        if (Index >=
                static_cast<uint32>(Count) ||
            Seen[Index] != 0 ||
            Path.Num() >=
                InRouteBudget)
        {
            OutError =
                TEXT(
                    "Drainage cycle or route "
                    "budget exceeded");

            return false;
        }

        Seen[Index] = 1;
        Path.Add(Index);

        const int32 Parent =
            InResult.Parent[Index];

        if (Parent == -1)
        {
            if (!InInput.Outlets.Contains(
                Index))
            {
                OutError =
                    TEXT(
                        "Uncertified route terminal");

                return false;
            }

            break;
        }

        if (Parent < 0 ||
            Parent >= Count ||
            InResult.SpillPlane[Parent] >
                InResult.SpillPlane[Index])
        {
            OutError =
                TEXT("Invalid upstream parent");

            return false;
        }

        const int32 CurrentX =
            static_cast<int32>(
                Index %
                static_cast<uint32>(
                    InInput.Width));

        const int32 CurrentY =
            static_cast<int32>(
                Index /
                static_cast<uint32>(
                    InInput.Width));

        const int32 ParentX =
            Parent %
            InInput.Width;

        const int32 ParentY =
            Parent /
            InInput.Width;

        if (FMath::Abs(
                ParentX -
                CurrentX) +
            FMath::Abs(
                ParentY -
                CurrentY) != 1)
        {
            OutError =
                TEXT(
                    "Nonadjacent drainage parent");

            return false;
        }

        Index =
            static_cast<uint32>(Parent);
    }

    if (InOutputWorkspace)
    {
        InOutputWorkspace->FreeArray(OutPath);
        OutPath = MoveTemp(Path);
    }
    else if (!VoxelGenerationAllocation::MoveRetainedArray(OutPath, Path, OutError))
    {
        return false;
    }

    OutError.Reset();
    return true;
}

bool VoxelHydrology::ValidateBasin(
    const FVoxelBasinInput& InInput,
    FVoxelBasinCertificate& OutCertificate,
    FString& OutError,
    const TAtomic<bool>* InCancel)
{
    if (IsCanceled(InCancel))
    {
        OutError = TEXT("Canceled");
        return false;
    }

    int32 Count = 0;

    if (!ValidateGridCount(
            InInput.Width,
            InInput.Height,
            Count) ||
        InInput.GroundPlane.Num() != Count ||
        InInput.Known.Num() != Count ||
        InInput.WaterMask.Num() != Count ||
        InInput.WaterPlane <
            HydrologyMinPlane ||
        InInput.WaterPlane >
            HydrologyMaxPlane)
    {
        OutError =
            TEXT("Invalid basin arrays");

        return false;
    }

    for (const TPair<
        FVoxelBasinConnectorKey,
        int32>& Pair :
        InInput.ConnectorPlanes)
    {
        if (Pair.Key.CellIndex >=
                static_cast<uint32>(Count) ||
            Pair.Key.Face >= 4 ||
            Pair.Value !=
                InInput.WaterPlane)
        {
            OutError =
                TEXT(
                    "Invalid/mismatched "
                    "water connector");

            return false;
        }
    }

    FVoxelBasinCertificate Certificate;

    uint32 FirstWaterCell = 0;
    bool bHasFirstWaterCell = false;

    for (uint32 Index = 0;
        Index <
            static_cast<uint32>(Count);
        ++Index)
    {
        if ((Index & 255u) == 0u &&
            IsCanceled(InCancel))
        {
            OutError = TEXT("Canceled");
            return false;
        }

        if (InInput.Known[Index] > 1 ||
            InInput.WaterMask[Index] > 1)
        {
            OutError =
                TEXT("Invalid basin flags");

            return false;
        }

        if (InInput.WaterMask[Index] == 0)
        {
            continue;
        }

        if (!bHasFirstWaterCell)
        {
            FirstWaterCell = Index;
            bHasFirstWaterCell = true;
        }

        ++Certificate.WaterCells;

        if (InInput.Known[Index] == 0 ||
            InInput.GroundPlane[Index] >=
                InInput.WaterPlane)
        {
            OutError =
                TEXT(
                    "Unknown or dry cell "
                    "in water footprint");

            return false;
        }

        for (uint8 Face = 0;
            Face < 4;
            ++Face)
        {
            uint32 Neighbor = 0;

            const bool bHasNeighbor =
                TryGetNeighbor(
                    Index,
                    Face,
                    InInput.Width,
                    InInput.Height,
                    Neighbor);

            if (bHasNeighbor &&
                InInput.WaterMask[Neighbor] != 0)
            {
                continue;
            }

            if (bHasNeighbor &&
                InInput.Known[Neighbor] != 0 &&
                InInput.GroundPlane[Neighbor] >=
                    InInput.WaterPlane)
            {
                ++Certificate.ClosedEdges;
                continue;
            }

            const FVoxelBasinConnectorKey
                ConnectorKey
                {
                    Index,
                    Face
                };

            const int32* ConnectorPlane =
                InInput.ConnectorPlanes.Find(
                    ConnectorKey);

            if (ConnectorPlane)
            {
                /**
                 * ConnectorPlane 在前面已经验证
                 * == WaterPlane。
                 * 这里不猜测外部水体，只接受调用者
                 * 明确认证过的 Connector。
                 */
                ++Certificate.ConnectorEdges;
                continue;
            }

            OutError =
                bHasNeighbor &&
                InInput.Known[Neighbor] == 0
                ? TEXT(
                    "Unknown shore cannot "
                    "certify a lake")
                : TEXT(
                    "Lake footprint leaks "
                    "through final shore");

            return false;
        }
    }

    if (Certificate.WaterCells == 0)
    {
        OutError =
            TEXT(
                "Empty basin is not "
                "a lake certificate");

        return false;
    }

    FVoxelGenerationWorkspace Workspace;
    TArray<uint8> Seen;
    TArray<uint32> Queue;
    if (!Workspace.ReserveArray(Seen, Count, OutError) ||
        !Workspace.ReserveArray(Queue, int32(Certificate.WaterCells), OutError))
    {
        return false;
    }
    Seen.Init(
        0,
        Count);

    Queue.Add(
        FirstWaterCell);

    Seen[FirstWaterCell] = 1;

    for (int32 QueueIndex = 0;
        QueueIndex < Queue.Num();
        ++QueueIndex)
    {
        if ((QueueIndex & 255) == 0 &&
            IsCanceled(InCancel))
        {
            OutError = TEXT("Canceled");
            return false;
        }

        const uint32 Index =
            Queue[QueueIndex];

        for (uint8 Face = 0;
            Face < 4;
            ++Face)
        {
            uint32 Neighbor = 0;

            if (TryGetNeighbor(
                    Index,
                    Face,
                    InInput.Width,
                    InInput.Height,
                    Neighbor) &&
                InInput.WaterMask[Neighbor] != 0 &&
                Seen[Neighbor] == 0)
            {
                Seen[Neighbor] = 1;
                Queue.Add(Neighbor);
            }
        }
    }

    if (static_cast<uint32>(
            Queue.Num()) !=
        Certificate.WaterCells)
    {
        OutError =
            TEXT(
                "Disconnected footprint must "
                "be separate lake bodies");

        return false;
    }

    OutCertificate =
        Certificate;

    OutError.Reset();
    return true;
}

bool VoxelHydrology::EvaluateRiverSection(
    int32 InOriginalGround,
    int32 InWaterPlane,
    int32 InDistanceCells,
    const FVoxelRiverShape& InShape,
    FVoxelRiverSection& OutSection,
    FString& OutError)
{
    if (InOriginalGround < HydrologyMinPlane ||
        InOriginalGround > HydrologyMaxPlane ||
        InWaterPlane < HydrologyMinPlane ||
        InWaterPlane > HydrologyMaxPlane - 1 ||
        InDistanceCells < 0 || InDistanceCells > 65536 ||
        InShape.BedHalfWidth < 1 || InShape.BedHalfWidth > 256 ||
        InShape.WaterHalfWidth < InShape.BedHalfWidth ||
        InShape.WaterHalfWidth > 256 ||
        InShape.BankWidth < 1 || InShape.BankWidth > 512 ||
        InShape.ShoreWidth < 1 || InShape.ShoreWidth > 1024 ||
        InShape.Depth < 1 || InShape.Depth > 256 ||
        InShape.MaxCutFill < 1 || InShape.MaxCutFill > 512 ||
        InWaterPlane - InShape.Depth < HydrologyMinPlane)
    {
        OutError = TEXT("Invalid river section");
        return false;
    }
    FVoxelRiverSection Section;
    Section.WaterPlane = InWaterPlane;
    Section.BedPlane = InWaterPlane - InShape.Depth;
    const int32 WetEnd = InShape.WaterHalfWidth;
    const int32 BankEnd = WetEnd + InShape.BankWidth;
    const int32 ShoreEnd = BankEnd + InShape.ShoreWidth;
    const int32 WetEdgePlane = WetEnd == InShape.BedHalfWidth ? Section.BedPlane : InWaterPlane - 1;
    const int32 BankPlane = FMath::Max(InWaterPlane,
        FMath::Min(InOriginalGround, InWaterPlane + InShape.Depth / 2));
    auto Blend = [](const int32 A, const int32 B,
        const int32 Position, const int32 Start, const int32 End)
    {
        const int32 Alpha = static_cast<int32>(
            static_cast<int64>(Position - Start) * 65536 /
            FMath::Max(1, End - Start));
        return A + static_cast<int32>(
            static_cast<int64>(B - A) * SmoothQ16(Alpha) / 65536);
    };
    if (InDistanceCells <= InShape.BedHalfWidth)
    {
        Section.GroundPlane = Section.BedPlane;
        Section.Zone = EVoxelRiverSurfaceZone::ChannelBed;
        Section.bWet = true;
    }
    else if (InDistanceCells <= WetEnd)
    {
        Section.GroundPlane = Blend(Section.BedPlane, InWaterPlane - 1,
            InDistanceCells, InShape.BedHalfWidth, WetEnd);
        Section.Zone = EVoxelRiverSurfaceZone::WetMargin;
        Section.bWet = true;
    }
    else if (InDistanceCells <= BankEnd)
    {
        Section.GroundPlane = Blend(WetEdgePlane, BankPlane,
            InDistanceCells, WetEnd, BankEnd);
        Section.Zone = EVoxelRiverSurfaceZone::DryBank;
    }
    else if (InDistanceCells <= ShoreEnd)
    {
        Section.GroundPlane = Blend(BankPlane, InOriginalGround,
            InDistanceCells, BankEnd, ShoreEnd);
        Section.Zone = EVoxelRiverSurfaceZone::Floodplain;
    }
    else
    {
        Section.GroundPlane = InOriginalGround;
    }
    const int64 Delta = static_cast<int64>(Section.GroundPlane) - InOriginalGround;
    if (FMath::Abs(Delta) > InShape.MaxCutFill)
    {
        Section.bExceededCutFill = true;
    }
    OutSection = Section;
    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGrid::IsValidIndex(
    uint32 InIndex) const
{
    return Width > 0 && Height > 0 && uint64(InIndex) < uint64(Width) * uint64(Height);
}

uint32 FVoxelHydrologyGrid::ToIndex(
    int32 InX,
    int32 InY) const
{
    check(InX >= 0);
    check(InY >= 0);
    check(InX < Width);
    check(InY < Height);

    const int64 Index = int64(InX) + int64(InY) * Width;
    check(Index <= MAX_uint32);
    return uint32(Index);
}

FIntPoint FVoxelHydrologyGrid::ToLocal(
    uint32 InIndex) const
{
    check(IsValidIndex(InIndex));

    return FIntPoint(
        static_cast<int32>(
            InIndex %
            static_cast<uint32>(Width)),
        static_cast<int32>(
            InIndex /
            static_cast<uint32>(Width)));
}

FIntPoint FVoxelHydrologyGrid::ToWorldHydrologyCell(
    uint32 InIndex) const
{
    return WorldMinCell +
        ToLocal(InIndex);
}

bool FVoxelHydrologyGrid::TryToWorldVoxelXY(const uint32 InIndex, FIntPoint& OutPoint) const
{
    if (Width <= 0 || Height <= 0 || CellSize <= 0 || uint64(InIndex) >= uint64(Width) * uint64(Height)) return false;
    const FIntPoint Local = ToLocal(InIndex);
    const int64 X = (int64(WorldMinCell.X) + Local.X) * CellSize;
    const int64 Y = (int64(WorldMinCell.Y) + Local.Y) * CellSize;
    if (X + CellSize <= VoxelGeneration::WorldCellMin || Y + CellSize <= VoxelGeneration::WorldCellMin) return false;
    // 边界格点只采自己的非空 cell 交集，不创建域外 halo 或复制边缘样本。
    return VoxelGeneration::TryWorldPoint(FInt64Vector2(FMath::Max(X, VoxelGeneration::WorldCellMin),
        FMath::Max(Y, VoxelGeneration::WorldCellMin)), OutPoint);
}

FVoxelHydrologyGenerator::FVoxelHydrologyGenerator(
    TSharedRef<
        const FVoxelGenerationRecipe,
        ESPMode::ThreadSafe> InRecipe,
    TSharedRef<
        const FVoxelTerrainGenerator,
        ESPMode::ThreadSafe> InTerrain)
    : Recipe(MoveTemp(InRecipe))
    , Terrain(MoveTemp(InTerrain))
{
}

bool FVoxelHydrologyGenerator::DescribeTopology(const FVoxelHydrologyRegionKey& InKey, const FVoxelGenerationSettings& Settings,
    FVoxelHydrologyGrid& Grid, FIntPoint& OutCoreMin, FIntPoint& OutCoreMax, FString& OutError)
{
    const int32 RegionSide =
        Settings.HydrologyRegionSide;

    const int32 Halo =
        Settings.HydrologyHaloCells;

    const int64 GridSide = int64(RegionSide) + int64(Halo) * 2;
    FInt64Vector2 CoreMin, CoreMax;
    if (Halo < 0 || !GetWorldHydrologyCore(InKey, Settings, CoreMin, CoreMax) || GridSide <= 0 ||
        GridSide > 4096)
    {
        OutError =
            TEXT("Voxel hydrology grid side is invalid");

        return false;
    }

    const int64 DomainMin = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, Settings.HydrologyCellSize);
    const int64 DomainMax = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, Settings.HydrologyCellSize) + 1;
    const FInt64Vector2 GridMin(FMath::Max(CoreMin.X - Halo, DomainMin), FMath::Max(CoreMin.Y - Halo, DomainMin));
    const FInt64Vector2 GridMax(FMath::Min(CoreMax.X + Halo, DomainMax), FMath::Min(CoreMax.Y + Halo, DomainMax));
    const int64 CellSize = Settings.HydrologyCellSize;
    OutCoreMin = FIntPoint(int32(FMath::Max(CoreMin.X * CellSize, VoxelGeneration::WorldCellMin)),
        int32(FMath::Max(CoreMin.Y * CellSize, VoxelGeneration::WorldCellMin)));
    OutCoreMax = FIntPoint(int32(FMath::Min(CoreMax.X * CellSize, VoxelGeneration::WorldCellMaxExclusive)),
        int32(FMath::Min(CoreMax.Y * CellSize, VoxelGeneration::WorldCellMaxExclusive)));

    Grid.WorldMinCell =
        FIntPoint(int32(GridMin.X), int32(GridMin.Y));

    Grid.Width =
        int32(GridMax.X - GridMin.X);

    Grid.Height =
        int32(GridMax.Y - GridMin.Y);

    Grid.CellSize =
        Settings.HydrologyCellSize;

    return true;
}

bool FVoxelHydrologyGenerator::BuildHeightGrid(
    const FVoxelHydrologyRegionKey& InKey,
    FVoxelHydrologyGrid& OutGrid, FIntPoint& OutCoreMin, FIntPoint& OutCoreMax,
    FString& OutError,
    const TAtomic<bool>* InCancel, const FFindHeightSource* InFindHeights) const
{
    const FVoxelGenerationSettings& Settings =
        Recipe->Settings;

    FVoxelHydrologyGrid Grid;
    if (!DescribeTopology(InKey, Settings, Grid, OutCoreMin, OutCoreMax, OutError)) return false;

    const int32 Count =
        Grid.Width *
        Grid.Height;
    if (!VoxelGenerationAllocation::RetainArray(Grid.GroundPlane, Count, OutError) ||
        !VoxelGenerationAllocation::RetainArray(Grid.RainWeight, Count, OutError) ||
        !VoxelGenerationAllocation::RetainArray(Grid.Allowed, Count, OutError))
    {
        return false;
    }

    Grid.GroundPlane.SetNumUninitialized(
        Count);

    Grid.RainWeight.SetNumUninitialized(
        Count);

    Grid.Allowed.Init(
        1,
        Count);

    FIntPoint FirstWorld, LastWorld;
    if (!Grid.TryToWorldVoxelXY(0, FirstWorld) || !Grid.TryToWorldVoxelXY(Count - 1, LastWorld))
    {
        OutError = TEXT("Invalid hydrology grid cell outside world domain");
        return false;
    }
    struct FHeightOverlap
    {
        TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe> Source;
        FIntRect Bounds;
        FIntPoint SourceMin;
    };
    TArray<FHeightOverlap, TInlineAllocator<4>> Overlaps;
    if (InFindHeights && Settings.HydrologyHaloCells > 0)
    {
        const FIntPoint Directions[] = { {-1, 0}, {1, 0}, {0, -1}, {0, 1} };
        for (const FIntPoint& Direction : Directions)
        {
            const int64 X = int64(InKey.Coordinate.X) + Direction.X;
            const int64 Y = int64(InKey.Coordinate.Y) + Direction.Y;
            if (X < MIN_int32 || X > MAX_int32 || Y < MIN_int32 || Y > MAX_int32) continue;
            TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe> Source;
            if (!(*InFindHeights)({FIntPoint(int32(X), int32(Y))}, Source) || !Source) continue;
            const auto& Other = Source->Grid;
            if (Other.CellSize != Grid.CellSize || Other.Width <= 0 || Other.Height <= 0 ||
                int64(Other.Width) * Other.Height != Other.GroundPlane.Num() || Other.RainWeight.Num() != Other.GroundPlane.Num()) continue;
            const int64 DX = int64(Other.WorldMinCell.X) - Grid.WorldMinCell.X;
            const int64 DY = int64(Other.WorldMinCell.Y) - Grid.WorldMinCell.Y;
            const FIntRect Bounds(int32(FMath::Clamp<int64>(DX, 0, Grid.Width)), int32(FMath::Clamp<int64>(DY, 0, Grid.Height)),
                int32(FMath::Clamp<int64>(DX + Other.Width, 0, Grid.Width)), int32(FMath::Clamp<int64>(DY + Other.Height, 0, Grid.Height)));
            if (Bounds.Min.X < Bounds.Max.X && Bounds.Min.Y < Bounds.Max.Y)
                Overlaps.Add({MoveTemp(Source), Bounds, FIntPoint(int32(Bounds.Min.X - DX), int32(Bounds.Min.Y - DY))});
        }
    }
    std::atomic<int32> LatticeLoads{0};
    std::atomic<int32> ReusedCells{0};
    const int32 RainPeriod = FMath::Max(8, Settings.ClimatePeriod / FMath::Max(1, Settings.HydrologyCellSize));
    VoxelTerrainParallel::ForRanges(Grid.Height, 8, [&](int32 Begin, int32 End)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologySampleHeightRows);
        FVoxelTerrainNoiseBatch Noise;
        int32 Reused = 0;
        ON_SCOPE_EXIT
        {
            LatticeLoads.fetch_add(Noise.GetLatticeLoads(), std::memory_order_relaxed);
            ReusedCells.fetch_add(Reused, std::memory_order_relaxed);
        };
        for (int32 LocalY = Begin;
            LocalY < End;
            ++LocalY)
        {
            if (InCancel &&
                InCancel->Load())
            {
                return;
            }
            const int32 HydroY = Grid.WorldMinCell.Y + LocalY;
            const int32 WorldY = int32(FMath::Max(int64(HydroY) * Grid.CellSize, VoxelGeneration::WorldCellMin));
            const int32 Row = LocalY * Grid.Width;
            for (int32 LocalX = 0; LocalX < Grid.Width;)
            {
                int32 NextSampleEnd = Grid.Width;
                const FHeightOverlap* Available = nullptr;
                for (const FHeightOverlap& Overlap : Overlaps)
                {
                    if (LocalY < Overlap.Bounds.Min.Y || LocalY >= Overlap.Bounds.Max.Y || LocalX >= Overlap.Bounds.Max.X) continue;
                    if (LocalX < Overlap.Bounds.Min.X) NextSampleEnd = FMath::Min(NextSampleEnd, Overlap.Bounds.Min.X);
                    else if (!Available || Overlap.Bounds.Max.X > Available->Bounds.Max.X) Available = &Overlap;
                }
                if (Available)
                {
                    const auto& Other = Available->Source->Grid;
                    const int32 Offset = (LocalY - Available->Bounds.Min.Y + Available->SourceMin.Y) * Other.Width +
                        LocalX - Available->Bounds.Min.X + Available->SourceMin.X;
                    const int32 Length = Available->Bounds.Max.X - LocalX;
                    FMemory::Memcpy(Grid.GroundPlane.GetData() + Row + LocalX, Other.GroundPlane.GetData() + Offset, SIZE_T(Length) * sizeof(int32));
                    FMemory::Memcpy(Grid.RainWeight.GetData() + Row + LocalX, Other.RainWeight.GetData() + Offset, SIZE_T(Length) * sizeof(uint32));
                    LocalX += Length;
                    Reused += Length;
                    continue;
                }
                for (; LocalX < NextSampleEnd; ++LocalX)
                {
                    const int32 HydroX = Grid.WorldMinCell.X + LocalX;
                    const int32 WorldX = int32(FMath::Max(int64(HydroX) * Grid.CellSize, VoxelGeneration::WorldCellMin));
                    Grid.GroundPlane[Row + LocalX] = Terrain->SampleSurfaceHeight(WorldX, WorldY, Noise);
                    const int32 Rain = Noise.Sample(EVoxelTerrainNoiseChannel::Rain, Settings.Seed, HydroX, HydroY, RainPeriod, 0x485944524F524149ull);
                    Grid.RainWeight[Row + LocalX] = uint32(1 + FMath::Clamp((Rain + 32768) * 7 / 65536, 0, 7));
                }
            }
        }
    });
    Overlaps.Reset();
    if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
    const int32 Reused = ReusedCells.load(std::memory_order_relaxed);
    const int64 NoiseSamples = int64(Count - Reused) * static_cast<uint8>(EVoxelTerrainNoiseChannel::Count);
    const int32 GridLatticeLoads = LatticeLoads.load(std::memory_order_relaxed);
    TRACE_COUNTER_ADD(HydrologyHeightNoiseSamples, NoiseSamples);
    TRACE_COUNTER_ADD(HydrologyHeightNoiseLatticeLoads, GridLatticeLoads);
    TRACE_COUNTER_ADD(HydrologyHeightReusedCells, Reused);
    if (InKey.Coordinate == FIntPoint::ZeroValue)
    {
        UE_LOG(LogTemp, Display, TEXT("Voxel hydrology height noise: region=(0,0) cells=%d samples=%lld latticeLoads=%d reusedCells=%d"),
            Count, NoiseSamples, GridLatticeLoads, Reused);
    }

    if (!AddOceanOutlets(Grid, OutError) || !AddCanonicalSinkOutlets(Grid, OutError))
    {
        return false;
    }

    if (Grid.OceanOutlets.IsEmpty() &&
        Grid.CanonicalSinkOutlets.IsEmpty())
    {
        OutError =
            TEXT(
                "Voxel hydrology grid has no "
                "certified outlet");

        return false;
    }

    OutGrid =
        MoveTemp(Grid);

    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::AddOceanOutlets(
    FVoxelHydrologyGrid& InOutGrid,
    FString& OutError) const
{
    const int32 SeaLevel =
        Recipe->Settings.SeaLevel;
    int32 OceanCount = 0;
    for (const int32 Ground : InOutGrid.GroundPlane)
    {
        OceanCount += Ground < SeaLevel ? 1 : 0;
    }
    if (!VoxelGenerationAllocation::RetainMap(InOutGrid.OceanOutlets, OceanCount, OutError))
    {
        return false;
    }

    for (uint32 Index = 0;
        Index <
            static_cast<uint32>(
                InOutGrid.GroundPlane.Num());
        ++Index)
    {
        if (InOutGrid.GroundPlane[Index] <
            SeaLevel)
        {
            InOutGrid.OceanOutlets.Add(
                Index,
                SeaLevel);
        }
    }
    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::AddCanonicalSinkOutlets(
    FVoxelHydrologyGrid& InOutGrid,
    FString& OutError) const
{
    const int32 Spacing =
        Recipe->Settings.HydrologySinkSpacing;
	const int64 DomainMin = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, InOutGrid.CellSize);
	const int64 DomainMax = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, InOutGrid.CellSize) + 1;

    const FInt64Vector2 GridMaxExclusive(
        int64(InOutGrid.WorldMinCell.X) + InOutGrid.Width,
        int64(InOutGrid.WorldMinCell.Y) + InOutGrid.Height);

    const int64 MinSinkX =
        VoxelGeneration::FloorDivideWide(
            InOutGrid.WorldMinCell.X,
            Spacing);

    const int64 MinSinkY =
        VoxelGeneration::FloorDivideWide(
            InOutGrid.WorldMinCell.Y,
            Spacing);

    const int64 MaxSinkX =
        VoxelGeneration::FloorDivideWide(
            GridMaxExclusive.X - 1,
            Spacing);

    const int64 MaxSinkY =
        VoxelGeneration::FloorDivideWide(
            GridMaxExclusive.Y - 1,
            Spacing);
    int32 SinkCapacity = 0;

    for (int64 SinkY = MinSinkY;
        SinkY <= MaxSinkY;
        ++SinkY)
    {
        for (int64 SinkX = MinSinkX;
            SinkX <= MaxSinkX;
            ++SinkX)
        {
            const FInt64Vector2 SinkOrigin(SinkX * Spacing, SinkY * Spacing);
            const FInt64Vector2 SinkMin(FMath::Max(SinkOrigin.X, DomainMin), FMath::Max(SinkOrigin.Y, DomainMin));
            const FInt64Vector2 SinkMax(FMath::Min(SinkOrigin.X + Spacing, DomainMax),
                FMath::Min(SinkOrigin.Y + Spacing, DomainMax));

            /**
             * 只有完整物理 Sink Tile 被当前 Grid+Halo 包住
             * 才允许选 Canonical Sink。
             * 世界边缘只裁掉全局物理域外部分，所有 Region 使用同一裁切。
             *
             * 这样相邻 Region 不会因为缺少 Tile 一部分
             * 而选出不同的局部最低点。
             */
            if (SinkMin.X <
                    InOutGrid.WorldMinCell.X ||
                SinkMin.Y <
                    InOutGrid.WorldMinCell.Y ||
                SinkMax.X >
                    GridMaxExclusive.X ||
                SinkMax.Y >
                    GridMaxExclusive.Y)
            {
                continue;
            }

            int32 BestGround =
                MAX_int32;

            uint32 BestIndex =
                MAX_uint32;

            for (int64 WorldY = SinkMin.Y;
                WorldY < SinkMax.Y;
                ++WorldY)
            {
                for (int64 WorldX = SinkMin.X;
                    WorldX < SinkMax.X;
                    ++WorldX)
                {
                    const int32 LocalX = int32(WorldX - InOutGrid.WorldMinCell.X);

                    const int32 LocalY = int32(WorldY - InOutGrid.WorldMinCell.Y);

                    const uint32 Index =
                        InOutGrid.ToIndex(
                            LocalX,
                            LocalY);

                    const int32 Ground =
                        InOutGrid.GroundPlane[Index];

                    if (Ground <
                            BestGround ||
                        (Ground == BestGround &&
                         Index < BestIndex))
                    {
                        BestGround =
                            Ground;

                        BestIndex =
                            Index;
                    }
                }
            }

            if (BestIndex == MAX_uint32)
            {
                continue;
            }

            if (!InOutGrid.OceanOutlets.Contains(
                    BestIndex) &&
                !InOutGrid.CanonicalSinkOutlets.Contains(
                    BestIndex))
            {
                if (InOutGrid.CanonicalSinkOutlets.Num() == SinkCapacity)
                {
                    const int32 Capacity = NextHydrologyCapacity(SinkCapacity + 1, SinkCapacity);
                    if (!VoxelGenerationAllocation::RetainMap(InOutGrid.CanonicalSinkOutlets, Capacity, OutError))
                    {
                        return false;
                    }
                    SinkCapacity = Capacity;
                }
                InOutGrid.CanonicalSinkOutlets.Add(
                    BestIndex,
                    BestGround);
            }
        }
    }
    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::BuildTopology(
    const FVoxelHydrologyRegionKey& InKey,
    FVoxelHydrologyPlan& OutPlan,
    FString& OutError,
    const TAtomic<bool>* InCancel, uint64 Epoch, uint64 Generation, const FFindHeightSource* InFindHeights) const
{
    TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyBuildTopology);
    const auto* Allocation = FVoxelGenerationAllocationScope::Get();
    if (!(Allocation ? Allocation->Check(OutError) : FVoxelGenerationAllocationScope::AllowPassive(OutError)))
    {
        return false;
    }
    FVoxelHydrologyPlan Plan;
    Plan.Key = InKey;

    if (!BuildHeightGrid(
            InKey,
            Plan.Grid, Plan.CoreMin, Plan.CoreMax,
            OutError,
            InCancel, InFindHeights))
    {
        return false;
    }

    FVoxelGenerationWorkspace Workspace;
    FVoxelDrainageResult Drainage;
    ON_SCOPE_EXIT
    {
        VoxelGenerationAllocation::FreeRetainedArray(Drainage.Parent);
    };
    const bool bHasOwnedSink = Algo::AnyOf(Plan.Grid.CanonicalSinkOutlets, [&](const TPair<uint32, int32>& Pair)
    {
        return IsOwnedLakeSink(Plan.Grid, Pair.Key, Recipe->Settings.HydrologyRegionSide, InKey);
    });
    if (bHasOwnedSink)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyTopologyDrainage);
        TMap<uint32, int32> Outlets;
        if (!Workspace.ReserveMap(Outlets, Plan.Grid.OceanOutlets.Num() + Plan.Grid.CanonicalSinkOutlets.Num(), OutError))
            return false;
        for (const auto& Pair : Plan.Grid.OceanOutlets) Outlets.Add(Pair.Key, Pair.Value);
        for (const auto& Pair : Plan.Grid.CanonicalSinkOutlets) Outlets.Add(Pair.Key, Pair.Value);
        const FHydrologyDrainageView View{Plan.Grid.WorldMinCell, Plan.Grid.Width, Plan.Grid.Height,
            Plan.Grid.GroundPlane, Plan.Grid.RainWeight, Plan.Grid.Allowed, Outlets};
        if (!BuildHydrologyDrainage<false>(View, Drainage, OutError, InCancel)) return false;
        Workspace.FreeMap(Outlets);
    }

    if (bHasOwnedSink && !BuildLakes(Plan.Grid, Drainage.Parent, InKey, Plan.Lakes, OutError, InCancel))
    {
        return false;
    }
    VoxelGenerationAllocation::FreeRetainedArray(Plan.Grid.Allowed);
    VoxelGenerationAllocation::FreeRetainedMap(Plan.Grid.CanonicalSinkOutlets);
    Plan.Lakes.Sort([](const FVoxelLakePlan& InFirst, const FVoxelLakePlan& InSecond)
    {
        return InFirst.Id < InSecond.Id;
    });
    if (!Plan.BuildSpatialIndex(OutError, InCancel)) return false;
    OutPlan = MoveTemp(Plan);
    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::BuildPlan(
    const FVoxelHydrologyRegionKey& InKey,
    FVoxelHydrologyPlan& OutPlan,
    FString& OutError,
    const TAtomic<bool>* InCancel) const
{
    const auto* Allocation = FVoxelGenerationAllocationScope::Get();
    if (!(Allocation ? Allocation->Check(OutError) : FVoxelGenerationAllocationScope::AllowPassive(OutError)))
    {
        return false;
    }
    FVoxelHydrologyPlan Plan;
    Plan.RiverShapeSmoothingPasses = Recipe->Settings.RiverShapeSmoothingPasses;
    Plan.RiverSeed = Recipe->Settings.Seed;
    Plan.RiverMeanderStrength = Recipe->Settings.RiverMeanderStrength;
    Plan.RiverMeanderFrequency = Recipe->Settings.RiverMeanderFrequency;
    Plan.RiverMeanderOctaves = Recipe->Settings.RiverMeanderOctaves;
    Plan.RiverMaxMeanderAngle = Recipe->Settings.RiverMaxMeanderAngle;
    Plan.Key = InKey;

    if (!BuildHeightGrid(
            InKey,
            Plan.Grid, Plan.CoreMin, Plan.CoreMax,
            OutError,
            InCancel))
    {
        return false;
    }

    FVoxelGenerationWorkspace Workspace;
    FVoxelDrainageInput DrainageInput;
    DrainageInput.WorldMinCell =
        Plan.Grid.WorldMinCell;
    DrainageInput.Width =
        Plan.Grid.Width;
    DrainageInput.Height =
        Plan.Grid.Height;
    if (!Workspace.ReserveArray(DrainageInput.GroundPlane, Plan.Grid.GroundPlane.Num(), OutError) ||
        !Workspace.ReserveArray(DrainageInput.RainWeight, Plan.Grid.RainWeight.Num(), OutError) ||
        !Workspace.ReserveArray(DrainageInput.Allowed, Plan.Grid.Allowed.Num(), OutError) ||
        !Workspace.ReserveMap(DrainageInput.Outlets,
            Plan.Grid.OceanOutlets.Num() + Plan.Grid.CanonicalSinkOutlets.Num(), OutError))
    {
        return false;
    }
    DrainageInput.GroundPlane.Append(Plan.Grid.GroundPlane);
    DrainageInput.RainWeight.Append(Plan.Grid.RainWeight);
    DrainageInput.Allowed.Append(Plan.Grid.Allowed);
    for (const auto& Pair : Plan.Grid.OceanOutlets)
    {
        DrainageInput.Outlets.Add(Pair.Key, Pair.Value);
    }

    for (const TPair<uint32, int32>& Pair :
        Plan.Grid.CanonicalSinkOutlets)
    {
        DrainageInput.Outlets.Add(
            Pair.Key,
            Pair.Value);
    }

    if (!VoxelHydrology::BuildDrainage(
            DrainageInput,
            Plan.Drainage,
            OutError,
            InCancel))
    {
        return false;
    }

    TArray<FVoxelRiverSource> Sources;

    if (!SelectRiverSources(
        Plan.Grid,
        Plan.Drainage,
        InKey,
        Sources,
        OutError,
        Workspace))
    {
        return false;
    }

    TSet<uint32> ClaimedDownstream;
    int32 ClaimedCapacity = 0;

    for (const FVoxelRiverSource& Source :
        Sources)
    {
        if (InCancel &&
            InCancel->Load())
        {
            OutError = TEXT("Canceled");
            return false;
        }

        FVoxelRiverRoute Route;

        if (!TraceRiver(
                Plan.Grid,
                DrainageInput,
                Plan.Drainage,
                InKey,
                Source,
                ClaimedDownstream,
                ClaimedCapacity,
                Workspace,
                Route,
                OutError))
        {
            return false;
        }

        if (Route.Points.Num() >= 2)
        {
            if (Plan.Rivers.Num() == Plan.Rivers.Max() && !VoxelGenerationAllocation::RetainArray(
                Plan.Rivers, NextHydrologyCapacity(Plan.Rivers.Num() + 1, Plan.Rivers.Max()), OutError))
            {
                return false;
            }
            Plan.Rivers.Add(
                MoveTemp(Route));
        }
        else
        {
            VoxelGenerationAllocation::FreeRetainedArray(Route.Points);
        }
    }

    if (!BuildLakes(
            Plan.Grid,
            Plan.Drainage.Parent,
            InKey,
            Plan.Lakes,
            OutError,
            InCancel))
    {
        return false;
    }
	Workspace.FreeArray(DrainageInput.GroundPlane);
	Workspace.FreeArray(DrainageInput.RainWeight);
	Workspace.FreeArray(DrainageInput.Allowed);
	Workspace.FreeMap(DrainageInput.Outlets);
	Workspace.FreeArray(Sources);
	Workspace.FreeSet(ClaimedDownstream);

    Plan.Rivers.Sort(
        [](const FVoxelRiverRoute& InA,
           const FVoxelRiverRoute& InB)
        {
            return InA.Id < InB.Id;
        });

    Plan.Lakes.Sort(
        [](const FVoxelLakePlan& InA,
           const FVoxelLakePlan& InB)
        {
            return InA.Id < InB.Id;
        });

	if (!Plan.Finalize(OutError, InCancel))
	{
		return false;
	}
	if (!Plan.ValidateRiverRoutes(OutError)) return false;

    OutPlan =
        MoveTemp(Plan);

    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::SelectRiverSources(
    const FVoxelHydrologyGrid& InGrid,
    const FVoxelDrainageResult& InDrainage,
    const FVoxelHydrologyRegionKey& InOwnerRegion,
    TArray<FVoxelRiverSource>& OutSources,
    FString& OutError,
    FVoxelGenerationWorkspace& InOutputWorkspace) const
{
    OutSources.Reset();

    const int32 SourceThreshold =
        Recipe->Settings.RiverSourceAccumulation;

    const int32 SourceSpacing =
        Recipe->Settings.RiverSourceSpacing;

    FInt64Vector2 CoreMin, CoreMax;
    if (!GetWorldHydrologyCore(InOwnerRegion, Recipe->Settings, CoreMin, CoreMax))
    {
        OutError = TEXT("Invalid hydrology source core outside world domain");
        return false;
    }

    FVoxelGenerationWorkspace Workspace;
    TMap<FIntPoint, FVoxelRiverSource>
        BestPerSourceCell;
    TArray<FVoxelRiverSource> Continuations;
    int32 SourceMapCapacity = 0;

    for (uint32 Index = 0;
        Index <
            static_cast<uint32>(
                InDrainage.Accumulation.Num());
        ++Index)
    {
        const uint64 Accumulation =
            InDrainage.Accumulation[Index];

        if (Accumulation <
            static_cast<uint64>(
                SourceThreshold))
        {
            continue;
        }

        const FIntPoint WorldCell =
            InGrid.ToWorldHydrologyCell(
                Index);

        if (WorldCell.X < CoreMin.X ||
            WorldCell.Y < CoreMin.Y ||
            WorldCell.X >= CoreMax.X ||
            WorldCell.Y >= CoreMax.Y)
        {
            continue;
        }

        /**
         * 只选“第一次达到阈值”的 Headwater。
         * 如果任意上游 Child 自己已经达到阈值，
         * 当前点属于已有河道下游，不再生成新 Source。
         */
        bool bHasQualifiedChild = false;
        bool bHasCoreQualifiedChild = false;
        bool bHasOutsideQualifiedChild = false;
		uint32 ContinuationUpstreamIndex = MAX_uint32;
		uint64 UpstreamAccumulation = 0;
		FIntPoint UpstreamWorldCell(MAX_int32, MAX_int32);

        for (uint8 Face = 0;
            Face < 4;
            ++Face)
        {
            uint32 Neighbor = 0;

            if (!TryGetNeighbor(
                    Index,
                    Face,
                    InGrid.Width,
                    InGrid.Height,
                    Neighbor))
            {
                continue;
            }

            if (InDrainage.Parent[Neighbor] ==
                    static_cast<int32>(Index) &&
                InDrainage.Accumulation[Neighbor] >=
                    static_cast<uint64>(
                        SourceThreshold))
            {
                bHasQualifiedChild = true;
                const FIntPoint Upstream = InGrid.ToWorldHydrologyCell(Neighbor);
                const bool bUpstreamInCore = Upstream.X >= CoreMin.X &&
                    Upstream.Y >= CoreMin.Y && Upstream.X < CoreMax.X &&
                    Upstream.Y < CoreMax.Y;
                bHasCoreQualifiedChild |= bUpstreamInCore;
                bHasOutsideQualifiedChild |= !bUpstreamInCore;
				if (!bUpstreamInCore &&
					(ContinuationUpstreamIndex == MAX_uint32 ||
					InDrainage.Accumulation[Neighbor] > UpstreamAccumulation ||
					(InDrainage.Accumulation[Neighbor] == UpstreamAccumulation &&
						(Upstream.X < UpstreamWorldCell.X ||
							(Upstream.X == UpstreamWorldCell.X && Upstream.Y < UpstreamWorldCell.Y)))))
				{
					ContinuationUpstreamIndex = Neighbor;
					UpstreamAccumulation = InDrainage.Accumulation[Neighbor];
					UpstreamWorldCell = Upstream;
				}
            }
        }

        const bool bContinuation = bHasQualifiedChild &&
            bHasOutsideQualifiedChild && !bHasCoreQualifiedChild;
        if (bHasQualifiedChild && !bContinuation)
        {
            continue;
        }

        const FIntPoint SourceBucket(
            VoxelGeneration::FloorDivide(
                WorldCell.X,
                SourceSpacing),
            VoxelGeneration::FloorDivide(
                WorldCell.Y,
                SourceSpacing));

        FVoxelRiverSource Candidate;
        Candidate.GridIndex = Index;
		Candidate.ContinuationUpstreamIndex = bContinuation
			? ContinuationUpstreamIndex : MAX_uint32;
        Candidate.Accumulation =
            Accumulation;
        Candidate.bContinuation = bContinuation;
        Candidate.Id =
            VoxelGeneration::MakeStableId(
                Recipe->Settings.Seed,
                FIntVector(
                    WorldCell.X,
                    WorldCell.Y,
                    0),
                bContinuation ? 0x5249564552434F4Eull : 0x5249564552535243ull,
                0);

        if (bContinuation)
        {
            if (Continuations.Num() == Continuations.Max() && !Workspace.ReserveArray(Continuations,
                NextHydrologyCapacity(Continuations.Num() + 1, Continuations.Max()), OutError))
            {
                return false;
            }
            Continuations.Add(Candidate);
            continue;
        }

        FVoxelRiverSource* Existing =
            BestPerSourceCell.Find(
                SourceBucket);

        if (!Existing ||
            Candidate.Accumulation >
                Existing->Accumulation ||
            (Candidate.Accumulation ==
                Existing->Accumulation &&
             Candidate.Id <
                Existing->Id))
        {
            if (!Existing && BestPerSourceCell.Num() == SourceMapCapacity)
            {
                const int32 Capacity = NextHydrologyCapacity(SourceMapCapacity + 1, SourceMapCapacity);
                if (!Workspace.ReserveMap(BestPerSourceCell, Capacity, OutError))
                {
                    return false;
                }
                SourceMapCapacity = Capacity;
            }
            BestPerSourceCell.FindOrAdd(SourceBucket) = Candidate;
        }
    }

    if (!InOutputWorkspace.ReserveArray(OutSources,
        BestPerSourceCell.Num() + Continuations.Num(), OutError))
    {
        return false;
    }
    for (const auto& Pair : BestPerSourceCell)
    {
        OutSources.Add(Pair.Value);
    }
    OutSources.Append(Continuations);

    OutSources.Sort(
        [](const FVoxelRiverSource& InA,
           const FVoxelRiverSource& InB)
        {
            return InA.Id < InB.Id;
        });
    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::TraceRiver(
    const FVoxelHydrologyGrid& InGrid,
    const FVoxelDrainageInput& InInput,
    const FVoxelDrainageResult& InDrainage,
    const FVoxelHydrologyRegionKey& InOwnerRegion,
    const FVoxelRiverSource& InSource,
    TSet<uint32>& InOutClaimedDownstream,
    int32& InOutClaimedCapacity,
    FVoxelGenerationWorkspace& InWorkspace,
    FVoxelRiverRoute& OutRoute,
    FString& OutError) const
{
    FVoxelGenerationWorkspace Workspace;
    TArray<uint32> Path;

    if (!VoxelHydrology::TraceDrainage(
            InInput,
            InDrainage,
            InSource.GridIndex,
            Recipe->Settings.RiverTraceBudget,
            Path,
            OutError,
            &Workspace))
    {
        return false;
    }
	if (InSource.bContinuation &&
		InSource.ContinuationUpstreamIndex != MAX_uint32)
	{
		if (!Workspace.ReserveArray(Path, Path.Num() + 1, OutError))
		{
			return false;
		}
		Path.Insert(InSource.ContinuationUpstreamIndex, 0);
	}

    FVoxelRiverRoute Route;
    Route.Id =
        InSource.Id;
    Route.OwnerRegion =
        InOwnerRegion;
    Route.bContinuation = InSource.bContinuation;
    if (!VoxelGenerationAllocation::RetainArray(Route.Points, Path.Num(), OutError))
    {
        return false;
    }

    bool bHasBounds = false;

    for (int32 PathIndex = 0;
        PathIndex < Path.Num();
        ++PathIndex)
    {
        const uint32 GridIndex =
            Path[PathIndex];

        FIntPoint WorldVoxel;
        if (!InGrid.TryToWorldVoxelXY(GridIndex, WorldVoxel))
        {
            OutError = TEXT("Invalid river route cell outside world domain");
            return false;
        }

        const uint64 Accumulation =
            InDrainage.Accumulation[
                GridIndex];

        const FResolvedRiverSize Size = ResolveRiverSize(
            Accumulation, Recipe->Settings);

        FVoxelRiverRoutePoint Point;
        Point.Position =
            WorldVoxel;

        Point.WaterZ =
            InDrainage.SpillPlane[
                GridIndex];

        Point.BedHalfWidth = Size.BedHalfWidth;
        Point.WaterHalfWidth = Size.WaterHalfWidth;
        Point.BankWidth = Size.BankWidth;
        Point.ShoreWidth = Size.ShoreWidth;
        Point.Depth = Size.Depth;

        Point.Accumulation =
            Accumulation;

        Route.Points.Add(
            Point);

        if (!bHasBounds)
        {
            Route.Min =
                WorldVoxel;
            Route.Max =
                WorldVoxel;
            bHasBounds = true;
        }
        else
        {
            Route.Min.X =
                FMath::Min(
                    Route.Min.X,
                    WorldVoxel.X);

            Route.Min.Y =
                FMath::Min(
                    Route.Min.Y,
                    WorldVoxel.Y);

            Route.Max.X =
                FMath::Max(
                    Route.Max.X,
                    WorldVoxel.X);

            Route.Max.Y =
                FMath::Max(
                    Route.Max.Y,
                    WorldVoxel.Y);
        }

        /**
         * 已经有更早 StableId Route 声明该下游 Cell，
         * 当前 Route 到这里结束并视为汇流。
         *
         * Source 自己的第一个 Cell 不能触发。
         */
        if (PathIndex > 0 &&
            InOutClaimedDownstream.Contains(
                GridIndex))
        {
            break;
        }

        if (!InOutClaimedDownstream.Contains(GridIndex))
        {
            if (InOutClaimedDownstream.Num() == InOutClaimedCapacity)
            {
                const int32 Capacity = NextHydrologyCapacity(InOutClaimedCapacity + 1, InOutClaimedCapacity);
                if (!InWorkspace.ReserveSet(InOutClaimedDownstream, Capacity, OutError))
                {
                    return false;
                }
                InOutClaimedCapacity = Capacity;
            }
            InOutClaimedDownstream.Add(GridIndex);
        }
    }

    OutRoute =
        MoveTemp(Route);

    OutError.Reset();
    return true;
}

bool FVoxelHydrologyGenerator::BuildLakes(const FVoxelHydrologyGrid& InGrid, TConstArrayView<int32> InParents,
    const FVoxelHydrologyRegionKey& InOwnerRegion, TArray<FVoxelLakePlan>& OutLakes, FString& OutError,
    const TAtomic<bool>* InCancel) const
{
    TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyBuildLakes);
    OutLakes.Reset();
    OutError.Reset();
    const auto Canceled = [&]()
    {
        if (!IsCanceled(InCancel)) return false;
        OutError = TEXT("Canceled");
        return true;
    };
    if (Canceled()) return false;

    struct FOwnedBasin
    {
        uint32 Sink = 0;
        int32 WaterZ = MAX_int32;
        int32 WaterCells = 0;
        int32 FirstWet = INDEX_NONE;
        int32 QueueStart = 0;
        int32 OutputIndex = INDEX_NONE;
        FVoxelBasinCertificate Certificate;
    };
    FVoxelGenerationWorkspace Workspace;
    TArray<FOwnedBasin> Basins;
    if (!Workspace.ReserveArray(Basins, InGrid.CanonicalSinkOutlets.Num(), OutError)) return false;
    const int32 RegionSide = Recipe->Settings.HydrologyRegionSide;
    for (const auto& Pair : InGrid.CanonicalSinkOutlets)
    {
        const uint32 Sink = Pair.Key;
        if (InParents[Sink] == -1 && IsOwnedLakeSink(InGrid, Sink, RegionSide, InOwnerRegion))
            Basins.AddDefaulted_GetRef().Sink = Sink;
    }
    if (Basins.IsEmpty()) return true;
    Basins.Sort([](const FOwnedBasin& A, const FOwnedBasin& B) { return A.Sink < B.Sink; });

    const int32 Count = InGrid.GroundPlane.Num();
    TArray<int32> CellBasins;
    if (!Workspace.ReserveArray(CellBasins, Count, OutError)) return false;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyLakeCatchments);
        constexpr int32 Unresolved = -2;
        CellBasins.Init(Unresolved, Count);
        for (int32 Basin = 0; Basin < Basins.Num(); ++Basin) CellBasins[Basins[Basin].Sink] = Basin;
        // 只区分本区汇点。非本区的根共用 INDEX_NONE，仍然参与与本区之间的鞍部计算。
        for (int32 Index = 0; Index < Count; ++Index)
        {
            if ((Index & 1023) == 0 && Canceled()) return false;
            if (CellBasins[Index] != Unresolved) continue;
            int32 Current = Index;
            while (Current >= 0 && CellBasins[Current] == Unresolved) Current = InParents[Current];
            const int32 Basin = Current >= 0 ? CellBasins[Current] : INDEX_NONE;
            Current = Index;
            while (Current >= 0 && CellBasins[Current] == Unresolved)
            {
                CellBasins[Current] = Basin;
                Current = InParents[Current];
            }
        }
    }

    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyLakeSaddles);
        const int32 BatchCount = FMath::Clamp(FMath::Min(Count / Basins.Num(),
            FMath::DivideAndRoundUp(Count, 8192)), 1, 16);
        TArray<int32> Saddles;
        if (!Workspace.ReserveArray(Saddles, BatchCount * Basins.Num(), OutError)) return false;
        Saddles.Init(MAX_int32, BatchCount * Basins.Num());
        VoxelTerrainParallel::ForRanges(BatchCount, 1, [&](int32 Begin, int32 End)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyLakeSaddleRows);
            for (int32 Batch = Begin; Batch < End; ++Batch)
            {
                int32* Saddle = Saddles.GetData() + Batch * Basins.Num();
                const int32 First = int32(int64(Count) * Batch / BatchCount);
                const int32 Last = int32(int64(Count) * (Batch + 1) / BatchCount);
                for (int32 Cell = First; Cell < Last; ++Cell)
                {
                    if ((Cell & 1023) == 0 && IsCanceled(InCancel)) return;
                    const int32 Basin = CellBasins[Cell];
                    if (Basin == INDEX_NONE) continue;
                    for (uint8 Face = 0; Face < 4; ++Face)
                    {
                        uint32 Neighbor = 0;
                        if (!TryGetNeighbor(Cell, Face, InGrid.Width, InGrid.Height, Neighbor) ||
                            CellBasins[Neighbor] == Basin) continue;
                        Saddle[Basin] = FMath::Min(Saddle[Basin],
                            FMath::Max(InGrid.GroundPlane[Cell], InGrid.GroundPlane[Neighbor]));
                    }
                }
            }
        });
        if (Canceled()) return false;
        for (int32 Batch = 0; Batch < BatchCount; ++Batch)
            for (int32 Basin = 0; Basin < Basins.Num(); ++Basin)
                Basins[Basin].WaterZ = FMath::Min(Basins[Basin].WaterZ, Saddles[Batch * Basins.Num() + Basin]);
        Workspace.FreeArray(Saddles);
    }

    TArray<int32> Active;
    int32 TotalWet = 0;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyLakeFootprints);
        for (int32 Index = 0; Index < Count; ++Index)
        {
            if ((Index & 1023) == 0 && Canceled()) return false;
            int32& Owner = CellBasins[Index];
            if (Owner == INDEX_NONE) continue;
            FOwnedBasin& Basin = Basins[Owner];
            if (Basin.WaterZ == MAX_int32 || Basin.WaterZ <= InGrid.GroundPlane[Basin.Sink] ||
                InGrid.GroundPlane[Index] >= Basin.WaterZ)
            {
                Owner = INDEX_NONE;
                continue;
            }
            if (Basin.WaterCells == 0) Basin.FirstWet = Index;
            ++Basin.WaterCells;
        }
        if (!Workspace.ReserveArray(Active, Basins.Num(), OutError)) return false;
        for (int32 Index = 0; Index < Basins.Num(); ++Index)
        {
            FOwnedBasin& Basin = Basins[Index];
            if (Basin.WaterCells <= 0 || Basin.WaterCells > Recipe->Settings.LakeMaxCells) continue;
            Basin.QueueStart = TotalWet;
            TotalWet += Basin.WaterCells;
            Active.Add(Index);
        }
    }
    if (Active.IsEmpty()) return true;

    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyLakeCertificates);
        TArray<uint8> Visited;
        TArray<uint32> Queue;
        if (!Workspace.ReserveArray(Visited, Count, OutError) || !Workspace.ReserveArray(Queue, TotalWet, OutError))
            return false;
        Visited.Init(0, Count);
        Queue.SetNumUninitialized(TotalWet);
        const int32 Lanes = FMath::Clamp(TotalWet / 2048, 1, Active.Num());
        VoxelTerrainParallel::ForRanges(Active.Num(), FMath::DivideAndRoundUp(Active.Num(), Lanes), [&](int32 Begin, int32 End)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyLakeCertifyBatch);
            for (int32 ActiveIndex = Begin; ActiveIndex < End; ++ActiveIndex)
            {
                const int32 Owner = Active[ActiveIndex];
                FOwnedBasin& Basin = Basins[Owner];
                uint32* Cells = Queue.GetData() + Basin.QueueStart;
                Cells[0] = Basin.FirstWet;
                Visited[Basin.FirstWet] = 1;
                int32 Found = 1;
                uint32 ClosedEdges = 0;
                bool bClosed = true;
                // 生成网格已知且无跨域连接。每一条湿边必须邻接同一湖或有足够高的干岸。
                for (int32 Head = 0; Head < Found && bClosed; ++Head)
                {
                    if ((Head & 255) == 0 && IsCanceled(InCancel)) return;
                    for (uint8 Face = 0; Face < 4; ++Face)
                    {
                        uint32 Neighbor = 0;
                        if (!TryGetNeighbor(Cells[Head], Face, InGrid.Width, InGrid.Height, Neighbor))
                        {
                            bClosed = false;
                            break;
                        }
                        if (CellBasins[Neighbor] == Owner)
                        {
                            if (!Visited[Neighbor])
                            {
                                Visited[Neighbor] = 1;
                                Cells[Found++] = Neighbor;
                            }
                        }
                        else if (InGrid.GroundPlane[Neighbor] >= Basin.WaterZ) ++ClosedEdges;
                        else
                        {
                            bClosed = false;
                            break;
                        }
                    }
                }
                if (bClosed && Found == Basin.WaterCells)
                {
                    Basin.Certificate.WaterCells = Found;
                    Basin.Certificate.ClosedEdges = ClosedEdges;
                }
            }
        });
        if (Canceled()) return false;
        Workspace.FreeArray(Visited);
        Workspace.FreeArray(Queue);
    }

    for (int32 Index : Active)
    {
        FOwnedBasin& Basin = Basins[Index];
        if (!Basin.Certificate.WaterCells) continue;
        if (OutLakes.Num() == OutLakes.Max() && !VoxelGenerationAllocation::RetainArray(
            OutLakes, NextHydrologyCapacity(OutLakes.Num() + 1, OutLakes.Max()), OutError)) return false;
        Basin.OutputIndex = OutLakes.Num();
        FVoxelLakePlan& Lake = OutLakes.AddDefaulted_GetRef();
        const FIntPoint SinkCell = InGrid.ToWorldHydrologyCell(Basin.Sink);
        Lake.OwnerRegion = InOwnerRegion;
        Lake.WaterZ = Basin.WaterZ;
        Lake.Certificate = Basin.Certificate;
        Lake.Id = VoxelGeneration::MakeStableId(Recipe->Settings.Seed, FIntVector(SinkCell.X, SinkCell.Y, Basin.WaterZ),
            0x4C414B45504C414Eull, 0);
        if (!VoxelGenerationAllocation::RetainArray(Lake.Cells, Basin.WaterCells, OutError)) return false;
    }
    if (OutLakes.IsEmpty()) return true;
    // 单次行序扫描维持原有的湖格顺序及空间索引指纹。
    for (int32 Index = 0; Index < Count; ++Index)
    {
        if ((Index & 1023) == 0 && Canceled()) return false;
        const int32 Basin = CellBasins[Index];
        if (Basin == INDEX_NONE || Basins[Basin].OutputIndex == INDEX_NONE) continue;
        FIntPoint Point;
        if (!InGrid.TryToWorldVoxelXY(Index, Point))
        {
            OutError = TEXT("Invalid lake cell outside world domain");
            return false;
        }
        OutLakes[Basins[Basin].OutputIndex].Cells.Add(Point);
    }
    return true;
}
