#include "Voxel/Generation/Hydrology/VoxelHydrologyComponent.h"

#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Generation/Hydrology/VoxelRiverCorridor.h"
#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/Terrain/VoxelTerrainNoiseBatch.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"
#include "Voxel/Generation/VoxelGenerationRecipe.h"

namespace
{
    // 所有入流、出流及相邻水文区域都用同一世界坐标求控制点。
    FIntPoint GetRiverControl(const FIntPoint& Cell, const FVoxelGenerationSettings& Settings)
    {
        const int32 Amplitude = FMath::Min(Settings.RiverMeanderStrength, Settings.HydrologyCellSize / 4);
        if (Amplitude == 0) return Cell;
        int64 XNoise = 0, YNoise = 0;
        int32 WeightSum = 0;
        for (int32 Octave = 0; Octave < Settings.RiverMeanderOctaves; ++Octave)
        {
            const int32 Weight = 1 << (Settings.RiverMeanderOctaves - Octave - 1);
            const int32 Period = FMath::Max(Settings.HydrologyCellSize, Settings.RiverMeanderFrequency >> Octave);
            XNoise += int64(Weight) * VoxelGeneration::Noise2D(Settings.Seed, Cell.X, Cell.Y, Period, 0x5249564552580000ull + Octave);
            YNoise += int64(Weight) * VoxelGeneration::Noise2D(Settings.Seed, Cell.X, Cell.Y, Period, 0x5249564552590000ull + Octave);
            WeightSum += Weight;
        }
        const int64 Wavelength = FMath::Max(int64(Settings.HydrologyCellSize) * 4, int64(Settings.RiverMeanderFrequency) * 2);
        const auto Move = [&](const int32 Coordinate, const int32 Along, const int64 Noise, const uint64 Salt)
        {
            // 两轴分别沿横向坐标造弯。低频噪声改变相位和幅度，即使单个噪声场处于平坦带也有弯道。
            const int64 Value = Noise / WeightSum;
            const int64 PhaseOrigin = int64(VoxelGeneration::Mix(uint64(uint32(Settings.Seed)) ^ Salt) % uint64(Wavelength));
            int64 Phase = (int64(Along) + PhaseOrigin + Value * Wavelength / 131072) % Wavelength;
            if (Phase < 0) Phase += Wavelength;
            const int64 Cycle = Phase * 131072 / Wavelength;
            const int64 T = Cycle & 65535;
            const int64 Smooth = (T * T / 65536) * (196608 - 2 * T) / 65536;
            const int64 Wave = Cycle < 65536 ? Smooth - 32768 : 32768 - Smooth;
            const int64 Offset = FMath::DivideAndRoundNearest((3 * Wave + Value) * Amplitude, int64(131072));
            return int32(FMath::Clamp(int64(Coordinate) + Offset, VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1));
        };
        return FIntPoint(Move(Cell.X, Cell.Y, XNoise, 0x5249564552504858ull),
            Move(Cell.Y, Cell.X, YNoise, 0x5249564552504859ull));
    }
    // Fit only the final meander samples. Regional topology and discharge do not sample a river footprint.
    bool FitRiverCrossSections(FVoxelRiverRoute& River, const FVoxelHydrologyComponentNode& Source,
        const FVoxelHydrologyComponentNode& Outlet, const FVoxelTerrainGenerator& Terrain, const TAtomic<bool>* Cancel)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFitRiverCrossSections);
        auto& Points = River.MeanderPoints;
        if (Points.Num() < 2) return true;
        FVoxelTerrainNoiseBatch CenterNoise, LeftNoise, RightNoise;
        for (int32 Index = 0; Index < Points.Num(); ++Index)
        {
            if ((Index & 15) == 0 && Cancel && Cancel->Load()) return false;
            auto& Point = Points[Index];
            const bool bFirst = Index == 0;
            const bool bLast = Index == Points.Num() - 1;
            if (bLast && Outlet.bReceiver) continue;
            // All tributaries and the outgoing owner use the same cross section at a shared node.
            const FIntPoint Before = bFirst ? Source.Cell : bLast ? Outlet.Cell : Points[Index-1].Position;
            const FIntPoint After = bFirst ? Source.ParentCell : bLast ? Outlet.ParentCell : Points[Index+1].Position;
            const int64 NormalX = int64(Before.Y) - After.Y;
            const int64 NormalY = int64(After.X) - Before.X;
            const int64 AX = FMath::Abs(NormalX), AY = FMath::Abs(NormalY);
            const int64 Length8 = 8 * FMath::Max(AX, AY) + 3 * FMath::Min(AX, AY);
            int32 Cap = Terrain.SampleSurfaceHeight(Point.Position.X, Point.Position.Y, CenterNoise);
            if (Length8 > 0)
            {
                const auto ReadBank = [&](const int32 Side, const int32 Bias, FVoxelTerrainNoiseBatch& Noise)
                {
                    const int32 WetWidth = VoxelHydrology::GetRiverSideWaterWidth(Point.WaterHalfWidth, Point.BankWidth, Point.Depth, Bias);
                    const int64 Distance8 = int64(Side) * 8 * (WetWidth + 1);
                    const auto Coordinate = [&](const int32 Origin, const int64 Normal)
                    {
                        const int64 Offset = FMath::DivideAndRoundNearest(Normal * Distance8, Length8);
                        return int32(FMath::Clamp(int64(Origin) + Offset, VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1));
                    };
                    return Terrain.SampleSurfaceHeight(Coordinate(Point.Position.X, NormalX), Coordinate(Point.Position.Y, NormalY), Noise);
                };
                Cap = FMath::Min3(Cap, ReadBank(1, Point.LeftBankBias, LeftNoise), ReadBank(-1, Point.RightBankBias, RightNoise));
            }
            Point.TerrainWaterCapZ = Cap - 1;
        }
        const int32 OutletWater = Points.Last().GetSurfaceWaterZ();
        int32 PreviousWater = Points[0].GetSurfaceWaterZ();
        for (int32 Index = 1; Index + 1 < Points.Num(); ++Index)
        {
            auto& Point = Points[Index];
            Point.TerrainWaterCapZ = FMath::Min(Point.TerrainWaterCapZ, FMath::Max(PreviousWater, OutletWater));
            PreviousWater = Point.GetSurfaceWaterZ();
        }
        return true;
    }
}

FVoxelRiverRoutePoint FVoxelHydrologyComponentBuild::BuildProfilePoint(const FVoxelHydrologyComponentNode& Node) const
{
    FVoxelRiverRoutePoint Point;
    Point.Position = Node.Cell;
    Point.Accumulation = Node.Accumulation;
    Point.WaterZ = Node.ChannelWaterZ;
    const auto& Settings = Recipe->Settings;
    const uint64 Relative = FMath::Max<uint64>(1, Point.Accumulation / FMath::Max<uint64>(1, Settings.RiverSourceAccumulation));
    const int32 Growth = FMath::Clamp(int32(FMath::FloorLog2(uint32(FMath::Min<uint64>(Relative, MAX_uint32)))), 0, Settings.RiverMaxGrowthLevels);
    Point.WaterHalfWidth = Settings.RiverBaseHalfWidth + Growth * Settings.RiverWidthGrowthPerLevel;
    Point.Depth = Settings.RiverBaseDepth + Growth * Settings.RiverDepthGrowthPerLevel;
    const int32 WetMargin = FMath::Max(1, FMath::DivideAndRoundUp(3 * (Point.Depth - 1), 2));
    Point.BedHalfWidth = FMath::Max(1, Point.WaterHalfWidth - WetMargin);
    Point.BankWidth = Settings.RiverBankWidth;
    Point.ShoreWidth = FMath::Max(Settings.RiverBankWidth + 1, Settings.RiverShoreWidth);
    return Point;
}

bool FVoxelHydrologyComponentBuild::BuildGeometry(FString& OutError, const TAtomic<bool>* InCancel)
{
    auto& Plan = Result.Plan;
    if (!bCertifiedGeometryInitialized)
    {
        if (!VoxelGenerationAllocation::RetainArray(Plan.Rivers, Nodes.Num(), OutError)) return false;
        Plan.RiverSeed = Recipe->Settings.Seed;
        Plan.RiverShapeSmoothingPasses = Recipe->Settings.RiverShapeSmoothingPasses;
        Plan.RiverMeanderStrength = Recipe->Settings.RiverMeanderStrength;
        Plan.RiverMeanderFrequency = Recipe->Settings.RiverMeanderFrequency;
        Plan.RiverMeanderOctaves = Recipe->Settings.RiverMeanderOctaves;
        Plan.RiverMaxMeanderAngle = Recipe->Settings.RiverMaxMeanderAngle;
        Plan.Grid.CellSize = Recipe->Settings.HydrologyCellSize;
        Plan.bCompleteRiverIndex = true;
        Plan.bMacroAuthoritative = true;
        Plan.CoreMin = FIntPoint(int32(VoxelGeneration::WorldCellMin), int32(VoxelGeneration::WorldCellMin));
        Plan.CoreMax = FIntPoint(int32(VoxelGeneration::WorldCellMaxExclusive), int32(VoxelGeneration::WorldCellMaxExclusive));
        bCertifiedGeometryInitialized = true;
    }
    int32 Work = 256;
    while (CertifiedGeometryNode < Nodes.Num() && Work-- > 0)
    {
        if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
        const auto& Node = Nodes[CertifiedGeometryNode];
        if (Node.bReceiver || Node.bGhost) { ++CertifiedGeometryNode; continue; }
        if (!Nodes.IsValidIndex(Node.Parent))
        { OutError = TEXT("HydrologyComponentConflict: macro channel has no downstream node"); return false; }
        const auto& Parent = Nodes[Node.Parent];
        if (Parent.ChannelWaterZ > Node.ChannelWaterZ || Parent.Cell == Node.Cell)
        { OutError = TEXT("HydrologyComponentConflict: invalid macro downstream profile"); return false; }
        if (!bCertifiedGeometryRouteStarted)
        {
            CertifiedGeometryRiver = Plan.Rivers.AddDefaulted();
            bCertifiedGeometryRouteStarted = true;
        }
        auto& River = Plan.Rivers[CertifiedGeometryRiver];
        if (!VoxelGenerationAllocation::RetainArray(River.Points, 2, OutError)) return false;
        River.Id = VoxelGeneration::MakeStableId(Recipe->Settings.Seed,
            FIntVector(Node.Cell.X, Node.Cell.Y, 0), 0x4d4143524f524956ull, 0);
        const int64 OwnerSpan = int64(Recipe->Settings.HydrologyCellSize) * Recipe->Settings.HydrologyRegionSide;
        River.OwnerRegion.Coordinate = FIntPoint(int32(VoxelGeneration::FloorDivideWide(Node.Cell.X, OwnerSpan)),
            int32(VoxelGeneration::FloorDivideWide(Node.Cell.Y, OwnerSpan)));
        const auto Midpoint = [](const FIntPoint& First, const FIntPoint& Second)
        {
            return FIntPoint(int32((int64(First.X) + Second.X) / 2), int32((int64(First.Y) + Second.Y) / 2));
        };
        FVoxelRiverRoutePoint Start = BuildProfilePoint(Node);
        FVoxelRiverRoutePoint End = BuildProfilePoint(Parent);
        // A selected source may also receive an existing river. Only a true headwater
        // starts at its cell; internal selected sources must retain the shared joint.
        const FIntPoint Control = GetRiverControl(Parent.Cell, Recipe->Settings);
        if (!Node.bHeadwater) Start.Position = Midpoint(GetRiverControl(Node.Cell, Recipe->Settings), Control);
        if (Parent.bHasParent && !Parent.bReceiver) End.Position = Midpoint(Control, GetRiverControl(Parent.ParentCell, Recipe->Settings));
        River.Points.Add(Start);
        River.Points.Add(End);
        bCertifiedGeometryRouteStarted = false;
        ++CertifiedGeometryNode;
    }
    if (CertifiedGeometryNode < Nodes.Num())
    { OutError = TEXT("YieldedImmediate: macro river edges"); return false; }
    // 每段只从宏观端点生成确定性曲线；不读取细地表，也不重求水位或河网。
    if (MacroGeometryIndex < Plan.Rivers.Num())
    {
        while (MacroGeometryNode < Nodes.Num() &&
            (Nodes[MacroGeometryNode].bReceiver || Nodes[MacroGeometryNode].bGhost))
        {
            ++MacroGeometryNode;
        }
        if (!Nodes.IsValidIndex(MacroGeometryNode) ||
            !Nodes.IsValidIndex(Nodes[MacroGeometryNode].Parent))
        {
            OutError = TEXT("HydrologyComponentConflict: missing macro curve parent");
            return false;
        }
        const auto& Parent = Nodes[Nodes[MacroGeometryNode].Parent];
        const FIntPoint Control = Parent.bReceiver ? Parent.Cell : GetRiverControl(Parent.Cell, Recipe->Settings);
        const FVoxelTerrainGenerator* Terrain = Config->Samplers.BoundRecipe == &Recipe.Get() ? Config->Samplers.Terrain.Get() : nullptr;
#if WITH_DEV_AUTOMATION_TESTS
        if (!Terrain && !Config->InputLease)
        {
            if (!UnfrozenTerrain)
            {
                FVoxelGenerationSamplers Samplers;
                if (!FVoxelGenerationSamplers::CreateUnfrozen(Recipe, Cache.GetResources(), Cache.GetControlConsumer(), Samplers, OutError)) return false;
                UnfrozenTerrain = MoveTemp(Samplers.Terrain);
            }
            Terrain = UnfrozenTerrain.Get();
        }
#endif
        if (!Terrain)
        {
            OutError = TEXT("Missing immutable terrain sampler for river cross sections");
            return false;
        }
        if (!Plan.BuildRiverGeometry(MacroGeometryIndex, OutError, InCancel, &Control)) return false;
        if (!FitRiverCrossSections(Plan.Rivers[MacroGeometryIndex], Nodes[MacroGeometryNode], Parent, *Terrain, InCancel))
        {
            OutError = TEXT("Canceled");
            return false;
        }
        ++MacroGeometryIndex;
        ++MacroGeometryNode;
        if (MacroGeometryIndex < Plan.Rivers.Num())
        { OutError = TEXT("YieldedImmediate: macro river curves"); return false; }
    }
    UE_LOG(LogTemp, Display, TEXT("Voxel macro river graph ready: selectedNodes=%d ownedCoarseCells=%d rivers=%d rain=%llu received=%llu"),
        Nodes.Num(), Result.DrainageCells.Num(), Plan.Rivers.Num(), Result.TotalRainWeight, Result.ReceivedRainWeight);
    OutError.Reset();
    return true;
}

bool FVoxelHydrologyComponentBuild::FinalizeProfileResult(FString& OutError,
    const TAtomic<bool>* InCancel)
{
    auto& Plan = Result.Plan;
    int32 Work = 512;
    auto Add = [&](uint64 Value) { CertifiedHash = VoxelGeneration::Mix(CertifiedHash ^ VoxelGeneration::Mix(Value)); };
    auto AddPosition = [&](const FIntPoint& P) { Add((uint64(uint32(P.X))<<32)|uint32(P.Y)); };
    while (Work > 0)
    {
        --Work;
        if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
        if (CertifiedFinalStage == 0)
        {
            if (CertifiedIndexRiver < Plan.Rivers.Num())
            {
                if (CertifiedIndexPoint < Plan.Rivers[CertifiedIndexRiver].MeanderPoints.Num())
                {
                    if (!Plan.ValidateRiverRoutePoint(CertifiedIndexRiver,CertifiedIndexPoint,OutError)) return false;
                    ++CertifiedIndexPoint; continue;
                }
                ++CertifiedIndexRiver; CertifiedIndexPoint = 0; continue;
            }
            CertifiedIndexRiver = 0; CertifiedFallStart = 0; CertifiedFallEnd = 1; CertifiedFinalStage = 1;
        }
        else if (CertifiedFinalStage == 1)
        {
            if (CertifiedIndexRiver < Plan.Rivers.Num())
            {
                const auto& Points = Plan.Rivers[CertifiedIndexRiver].MeanderPoints;
                if (CertifiedFallStart+1 >= Points.Num())
                { ++CertifiedIndexRiver; CertifiedFallStart = 0; CertifiedFallEnd = 1; continue; }
                if (CertifiedFallEnd >= Points.Num())
                { ++CertifiedFallStart; CertifiedFallEnd = CertifiedFallStart+1; continue; }
                const auto& Up = Points[CertifiedFallStart]; const auto& Down = Points[CertifiedFallEnd];
                const double Run = FVector2D(double(int64(Down.Position.X)-Up.Position.X),double(int64(Down.Position.Y)-Up.Position.Y)).Size();
                if (Run>24.0) { ++CertifiedFallStart; CertifiedFallEnd = CertifiedFallStart+1; continue; }
                const int64 Drop = int64(Up.GetSurfaceWaterZ()) - Down.GetSurfaceWaterZ();
                if (Drop<8 || double(Drop)*2.0<Run) { ++CertifiedFallEnd; continue; }
                FVoxelWaterfallSemantic Fall;
                Fall.Upstream = FIntVector(Up.Position.X,Up.Position.Y,Up.GetSurfaceWaterZ());
                Fall.Downstream = FIntVector(Down.Position.X,Down.Position.Y,Down.GetSurfaceWaterZ());
                Fall.HalfWidthCells = FMath::Min(Up.WaterHalfWidth,Down.WaterHalfWidth);
                Fall.Id.High = VoxelGeneration::Mix((uint64(uint32(Up.Position.X))<<32)|uint32(Up.Position.Y));
                Fall.Id.Low = VoxelGeneration::Mix((uint64(uint32(Down.Position.X))<<32)|uint32(Down.Position.Y)) ^ VoxelGeneration::Mix(uint64(uint32(Plan.RiverSeed)));
                if (Plan.Waterfalls.Num() == Plan.Waterfalls.Max())
                {
                    if (Plan.Waterfalls.Num()==MAX_int32) { OutError=TEXT("Oversized: waterfall semantics"); return false; }
                    const int32 Capacity = int32(FMath::Min<int64>(MAX_int32,FMath::Max<int64>(16,int64(Plan.Waterfalls.Max())*2)));
                    if (!VoxelGenerationAllocation::RetainArray(Plan.Waterfalls,Capacity,OutError)) return false;
                }
                Plan.Waterfalls.Add(Fall);
                CertifiedFallStart = CertifiedFallEnd+1; CertifiedFallEnd = CertifiedFallStart+1; continue;
            }
            CertifiedIndexRiver = 0; CertifiedIndexPoint = 1; CertifiedFinalStage = 2;
        }
        else if (CertifiedFinalStage == 2)
        {
            if (CertifiedIndexRiver < Plan.Rivers.Num())
            {
                const auto& Points = Plan.Rivers[CertifiedIndexRiver].MeanderPoints;
                if (CertifiedIndexPoint >= Points.Num()) { ++CertifiedIndexRiver; CertifiedIndexPoint=1; continue; }
                if (!CertifiedIndexBucketActive)
                {
                    const auto& A = Points[CertifiedIndexPoint-1]; const auto& B = Points[CertifiedIndexPoint];
                    const int64 Radius = FMath::Max(int64(A.WaterHalfWidth)+A.BankWidth+A.ShoreWidth,int64(B.WaterHalfWidth)+B.BankWidth+B.ShoreWidth);
                    const int64 MinX = FMath::Max(int64(FMath::Min(A.Position.X,B.Position.X))-Radius,VoxelGeneration::WorldCellMin);
                    const int64 MinY = FMath::Max(int64(FMath::Min(A.Position.Y,B.Position.Y))-Radius,VoxelGeneration::WorldCellMin);
                    const int64 MaxX = FMath::Min(int64(FMath::Max(A.Position.X,B.Position.X))+Radius,VoxelGeneration::WorldCellMaxExclusive-1);
                    const int64 MaxY = FMath::Min(int64(FMath::Max(A.Position.Y,B.Position.Y))+Radius,VoxelGeneration::WorldCellMaxExclusive-1);
                    CertifiedIndexMin = FIntPoint(int32(VoxelGeneration::FloorDivideWide(MinX,Plan.Grid.CellSize)),int32(VoxelGeneration::FloorDivideWide(MinY,Plan.Grid.CellSize)));
                    CertifiedIndexMax = FIntPoint(int32(VoxelGeneration::FloorDivideWide(MaxX,Plan.Grid.CellSize)),int32(VoxelGeneration::FloorDivideWide(MaxY,Plan.Grid.CellSize)));
                    CertifiedIndexCell = CertifiedIndexMin; CertifiedIndexBucketActive = true;
                }
                auto* Bucket = Plan.RiverSegmentsByHydrologyCell.Find(CertifiedIndexCell);
                if (!Bucket)
                {
                    if (Plan.RiverSegmentsByHydrologyCell.Num()==CertifiedIndexCapacity)
                    {
                        if (CertifiedIndexCapacity==MAX_int32) { OutError=TEXT("Oversized: river spatial buckets"); return false; }
                        const int32 Capacity=int32(FMath::Min<int64>(MAX_int32,FMath::Max<int64>(16,int64(CertifiedIndexCapacity)*2)));
                        if (!VoxelGenerationAllocation::RetainMap(Plan.RiverSegmentsByHydrologyCell,Capacity,OutError)) return false;
                        CertifiedIndexCapacity=Capacity;
                    }
                    Bucket=&Plan.RiverSegmentsByHydrologyCell.Add(CertifiedIndexCell);
                }
                if (Bucket->Num()==Bucket->Max())
                {
                    if (Bucket->Num()==MAX_int32) { OutError=TEXT("Oversized: river spatial references"); return false; }
                    const int32 Capacity=int32(FMath::Min<int64>(MAX_int32,FMath::Max<int64>(16,int64(Bucket->Max())*2)));
                    if (!VoxelGenerationAllocation::RetainArray(*Bucket,Capacity,OutError)) return false;
                }
                Bucket->Add({CertifiedIndexRiver,CertifiedIndexPoint});
                if (CertifiedIndexCell.X == CertifiedIndexMax.X)
                {
                    CertifiedIndexCell.X=CertifiedIndexMin.X;
                    if (CertifiedIndexCell.Y == CertifiedIndexMax.Y) { CertifiedIndexBucketActive=false; ++CertifiedIndexPoint; }
                    else ++CertifiedIndexCell.Y;
                }
                else ++CertifiedIndexCell.X;
                continue;
            }
            CertifiedFinalStage=3;
        }
        else if (CertifiedFinalStage==3)
        {
            if (!Plan.Lakes.IsEmpty())
            { OutError=TEXT("Invalid local lake in macro river publication"); return false; }
            CertifiedHash=VoxelGeneration::Mix(Recipe->RecipeHash ^ 0x5749445448524956ull);
            AddPosition(Result.Key); Add(Result.TotalRainWeight); Add(Result.IncomingRainWeight); Add(Result.ReceivedRainWeight); Add(Result.ExportedRainWeight); Add(uint64(Result.DrainageCells.Num()));
            CertifiedHashCursor=0; CertifiedFinalStage=4;
        }
        else if (CertifiedFinalStage==4)
        {
            if (CertifiedHashCursor<Result.DrainageCells.Num()) { AddPosition(Result.DrainageCells[CertifiedHashCursor++]); continue; }
            Add(uint64(Plan.Rivers.Num())); CertifiedIndexRiver=0; CertifiedIndexPoint=INDEX_NONE; CertifiedFinalStage=5;
        }
        else if (CertifiedFinalStage==5)
        {
            if (CertifiedIndexRiver<Plan.Rivers.Num())
            {
                const auto& River=Plan.Rivers[CertifiedIndexRiver];
                if (CertifiedIndexPoint==INDEX_NONE)
                { Add(River.Id.High); Add(River.Id.Low); Add(uint64(River.MeanderPoints.Num())); CertifiedIndexPoint=0; continue; }
                if (CertifiedIndexPoint<River.MeanderPoints.Num())
                {
                    const auto& P=River.MeanderPoints[CertifiedIndexPoint++];
                    AddPosition(P.Position); Add(uint32(P.WaterZ)); Add(uint32(P.BedHalfWidth)); Add(uint32(P.WaterHalfWidth));
                    Add(uint32(P.TerrainWaterCapZ));
                    Add(uint32(P.BankWidth)); Add(uint32(P.ShoreWidth)); Add(uint32(P.Depth)); Add(P.Accumulation);
                    Add(uint32(P.Curvature)); Add(uint32(P.MeanderOffset)); Add(P.bAnchor?1:0); Add(P.bWalkableMargins?1:0);
                    Add((uint32(uint8(P.LeftBankBias)) << 8) | uint8(P.RightBankBias)); continue;
                }
                ++CertifiedIndexRiver; CertifiedIndexPoint=INDEX_NONE; continue;
            }
            Result.Fingerprint=CertifiedHash==0?1:CertifiedHash; CertifiedFinalStage=7;
        }
        else { bProfilesSolved = true; OutError.Reset(); return true; }
    }
    OutError=TEXT("YieldedImmediate: certified river index and fingerprint"); return false;
}
