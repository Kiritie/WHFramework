#include "Voxel/Interaction/VoxelRaycast.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include <limits>
namespace
{
bool RayBox(const FVector&S,const FVector&D,const FBox&B,double&T,FVector&N,bool&Inside)
{
    double Near=-TNumericLimits<double>::Max(),Far=TNumericLimits<double>::Max();FVector NN(0,0,0),FN(0,0,0);
    for(int32 A=0;A<3;++A)
    {
        if(FMath::Abs(D[A])<1e-12){if(S[A]<B.Min[A]||S[A]>B.Max[A])return false;continue;}
        double X=(B.Min[A]-S[A])/D[A],Y=(B.Max[A]-S[A])/D[A];FVector NX(0,0,0),NY(0,0,0);NX[A]=-1;NY[A]=1;
        if(X>Y){Swap(X,Y);Swap(NX,NY);}if(X>Near){Near=X;NN=NX;}if(Y<Far){Far=Y;FN=NY;}if(Near>Far)return false;
    }
    if(Far<0)return false;Inside=Near<0;T=Inside?Far:Near;N=Inside?FN:NN;return FMath::IsFinite(T);
}
bool RayTriangle(const FVector&S,const FVector&D,const FVector&A,const FVector&B,const FVector&C,double&T,FVector&N)
{
    FVector E1=B-A,E2=C-A,P=FVector::CrossProduct(D,E2);double Det=FVector::DotProduct(E1,P);if(FMath::Abs(Det)<1e-12)return false;
    FVector Q=S-A;double U=FVector::DotProduct(Q,P)/Det;if(U<0||U>1)return false;
    FVector X=FVector::CrossProduct(Q,E1);double V=FVector::DotProduct(D,X)/Det;if(V<0||U+V>1)return false;
    T=FVector::DotProduct(E2,X)/Det;if(T<0)return false;N=FVector::CrossProduct(E1,E2).GetSafeNormal();if(FVector::DotProduct(N,D)>0)N=-N;return true;
}
bool RayBoxInterval(const FVector& Start, const FVector& Direction, const FBox& Bounds, double& Near, double& Far)
{
    Near = -TNumericLimits<double>::Max();
    Far = TNumericLimits<double>::Max();
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        if (FMath::Abs(Direction[Axis]) < 1.e-12)
        {
            if (Start[Axis] < Bounds.Min[Axis] || Start[Axis] > Bounds.Max[Axis]) return false;
            continue;
        }
        double A = (Bounds.Min[Axis] - Start[Axis]) / Direction[Axis];
        double B = (Bounds.Max[Axis] - Start[Axis]) / Direction[Axis];
        if (A > B) Swap(A, B);
        Near = FMath::Max(Near, A);
        Far = FMath::Min(Far, B);
        if (Near > Far) return false;
    }
    return Far >= 0.0;
}
}
FVoxelTraceResult FVoxelRaycast::Trace(const FVoxelWorldRuntime&W,const FVoxelRegistrySnapshot&R,const FVoxelShapeRegistry&H,
    const FVector&Start,const FVector&Direction,double MaxDistance,double BlockSize,EVoxelTraceGeometry Geometry)
{
    return TraceWithBlockReader(R, H, Start, Direction, MaxDistance, BlockSize, Geometry,
        [&W](const FIntVector& Position, FVoxelBlockState& State) { return W.TryGetBlock(Position, State); });
}

FVoxelTraceResult FVoxelRaycast::TraceWithBlockReader(const FVoxelRegistrySnapshot&R,const FVoxelShapeRegistry&H,
    const FVector&Start,const FVector&Direction,double MaxDistance,double BlockSize,EVoxelTraceGeometry Geometry,
    TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> ReadBlock)
{
    FVoxelTraceResult O;FIntVector Cell;
    if(!VoxelCoord::FromWorld(Start,BlockSize,Cell)||!FMath::IsFinite(MaxDistance)||MaxDistance<=0||MaxDistance>100000||Direction.ContainsNaN()||Direction.IsNearlyZero())
    {O.Status=EVoxelTraceStatus::Invalid;return O;}
    FVector D=Direction.GetSafeNormal(),S=Start/BlockSize;const double Limit=MaxDistance/BlockSize,Inf=TNumericLimits<double>::Max();
    FIntVector Step(0,0,0);FVector Next(Inf,Inf,Inf),Delta(Inf,Inf,Inf);
    for(int32 A=0;A<3;++A)if(FMath::Abs(D[A])>=1e-12){Step[A]=D[A]>0?1:-1;Delta[A]=FMath::Abs(1/D[A]);Next[A]=(Cell[A]+(Step[A]>0?1:0)-S[A])/D[A];}
    double Enter=0;const int32 MaxSteps=FMath::CeilToInt(Limit*1.733)+8;
    for(int32 Iter=0;Iter<MaxSteps&&Enter<=Limit;++Iter)
    {
        double Exit=FMath::Min(Limit,FMath::Min3(Next.X,Next.Y,Next.Z));
        if(Exit>Enter+1e-10)
        {
            FVoxelBlockState State;if(!ReadBlock(Cell,State)){O.Status=EVoxelTraceStatus::NeedsData;O.Index=Cell;return O;}
            double Best=Inf;FVector BestN(0,0,0);bool Inside=false;
            FIntVector BestOwner = Cell;
            FVoxelBlockState BestState = State;
            auto Accept=[&](double T,const FVector&N,bool IsInside,const FIntVector& Owner,FVoxelBlockState HitState)
            {
                if(T>=Enter-1e-9&&T<=Exit+1e-9&&T<Best)
                {Best=T;BestN=N;Inside=IsInside;BestOwner=Owner;BestState=HitState;}
            };
            if(!State.IsAir())
            {
                const auto*Def=R.Find(State.TypeId);const auto*Shape=Def?Def->FindShape(H, State.State):nullptr;
                if(!Shape){O.Status=EVoxelTraceStatus::Invalid;return O;}FVector LocalStart=S-FVector(Cell);
                const bool bCollision = Geometry == EVoxelTraceGeometry::Collision;
                const bool bSolid = Def->bSolid && !Shape->CollisionBoxes.IsEmpty();
                const bool bFullCube = bSolid && Shape->CollisionBoxes.Num() == 1 &&
                    Shape->CollisionBoxes[0].Min == FVector::ZeroVector && Shape->CollisionBoxes[0].Max == FVector::OneVector;
                const bool bCollisionQuads = bSolid && !bFullCube && !Shape->Quads.IsEmpty() && Shape->CollisionBoxes == Shape->SelectionBoxes;
                const TArray<FBox>& Boxes = bCollision ? Shape->CollisionBoxes : Shape->SelectionBoxes;
                if (!bCollision || (bSolid && !bCollisionQuads))
                {
                    for (const FBox& Box : Boxes)
                    {
                        double T;
                        FVector N;
                        bool bInside;
                        if (RayBox(LocalStart, D, Box, T, N, bInside)) Accept(T, N, bInside, Cell, State);
                    }
                }
                const TArray<FVoxelShapeQuad>& Quads = bCollision ? Shape->Quads : Shape->SelectionQuads;
                if (!bCollision || bCollisionQuads)
                {
                    for (const FVoxelShapeQuad& Q : Quads)
                    {
                        double T;
                        FVector N;
                        if (RayTriangle(LocalStart, D, Q.Vertices[0], Q.Vertices[1], Q.Vertices[2], T, N)) Accept(T, N, false, Cell, State);
                        if (RayTriangle(LocalStart, D, Q.Vertices[0], Q.Vertices[2], Q.Vertices[3], T, N)) Accept(T, N, false, Cell, State);
                    }
                }
            }
            double UnknownTime = Inf;
            FIntVector UnknownCell = FIntVector::ZeroValue;
            if (R.CustomModelBoundsCm.IsValid)
            {
                const FVector Origin(0.5, 0.5, 0.0);
                const FBox LocalBounds(Origin + R.CustomModelBoundsCm.Min / BlockSize,
                    Origin + R.CustomModelBoundsCm.Max / BlockSize);
                const FVector SegmentStart = S + D * Enter;
                const FVector SegmentEnd = S + D * Exit;
                FIntVector OwnerMin, OwnerMax;
                for (int32 Axis = 0; Axis < 3; ++Axis)
                {
                    const double Low = FMath::Min(SegmentStart[Axis], SegmentEnd[Axis]) - LocalBounds.Max[Axis];
                    const double High = FMath::Max(SegmentStart[Axis], SegmentEnd[Axis]) - LocalBounds.Min[Axis];
                    OwnerMin[Axis] = FMath::CeilToInt(FMath::Clamp(Low - 1.e-9, double(-VoxelBlock::MaxAbsCoordinate), double(VoxelBlock::MaxAbsCoordinate - 1)));
                    OwnerMax[Axis] = FMath::FloorToInt(FMath::Clamp(High + 1.e-9, double(-VoxelBlock::MaxAbsCoordinate), double(VoxelBlock::MaxAbsCoordinate - 1)));
                }
                for (int32 Z = OwnerMin.Z; Z <= OwnerMax.Z; ++Z)
                for (int32 Y = OwnerMin.Y; Y <= OwnerMax.Y; ++Y)
                for (int32 X = OwnerMin.X; X <= OwnerMax.X; ++X)
                {
                    const FIntVector Owner(X, Y, Z);
                    const FBox CandidateBounds(LocalBounds.Min + FVector(Owner), LocalBounds.Max + FVector(Owner));
                    double Near, Far;
                    if (!RayBoxInterval(S, D, CandidateBounds, Near, Far) || Far < Enter - 1.e-9 || Near > Exit + 1.e-9 ||
                        (Enter > 0.0 && Far <= Enter + 1.e-9)) continue;
                    FVoxelBlockState OwnerState;
                    if (Owner == Cell) OwnerState = State;
                    else if (!ReadBlock(Owner, OwnerState))
                    {
                        const double UnknownEntry = FMath::Max(Enter, Near);
                        if (UnknownEntry < UnknownTime) { UnknownTime = UnknownEntry; UnknownCell = Owner; }
                        continue;
                    }
                    const FVoxelRuntimeDefinition* Definition = OwnerState.IsAir() ? nullptr : R.Find(OwnerState.TypeId);
                    if (!OwnerState.IsAir() && !Definition) { O.Status = EVoxelTraceStatus::Invalid; return O; }
                    if (!Definition || Definition->Shape != EVoxelShapeKind::Custom ||
                        (Geometry == EVoxelTraceGeometry::Collision && !Definition->bSolid)) continue;
                    if (Definition->ModelBoundsCm.IsValid)
                    {
                        const FBox ModelBounds(FVector(Owner) + Origin + Definition->ModelBoundsCm.Min / BlockSize,
                            FVector(Owner) + Origin + Definition->ModelBoundsCm.Max / BlockSize);
                        if (!RayBoxInterval(S, D, ModelBounds, Near, Far) || Far < Enter - 1.e-9 || Near > Exit + 1.e-9) continue;
                    }
                    const FVector LocalStart = S - FVector(Owner);
                    const FVector ModelOrigin = Origin + Definition->ModelOffsetCm / BlockSize;
                    for (const FVoxelBakedModelSection& Section : Definition->BakedModel)
                    for (int32 Index = 0; Index < Section.Indices.Num(); Index += 3)
                    {
                        const FVector A = ModelOrigin + Section.PositionsCm[Section.Indices[Index]] / BlockSize;
                        const FVector B = ModelOrigin + Section.PositionsCm[Section.Indices[Index + 1]] / BlockSize;
                        const FVector C = ModelOrigin + Section.PositionsCm[Section.Indices[Index + 2]] / BlockSize;
                        double T; FVector N;
                        if (RayTriangle(LocalStart, D, A, B, C, T, N)) Accept(T, N, false, Owner, OwnerState);
                    }
                }
            }
            if (UnknownTime <= Best + 1.e-9 && UnknownTime <= Exit)
            { O.Status = EVoxelTraceStatus::NeedsData; O.Index = UnknownCell; return O; }
            if(Best<=Limit)
            {
                O.Status=EVoxelTraceStatus::Hit;O.Index=BestOwner;O.State=BestState;O.Distance=Best*BlockSize;O.Point=Start+D*O.Distance;O.Normal=BestN;O.bStartedInside=Inside;
                int32 A=0;if(FMath::Abs(BestN.Y)>FMath::Abs(BestN[A]))A=1;if(FMath::Abs(BestN.Z)>FMath::Abs(BestN[A]))A=2;
                O.PlacementIndex=Cell;
                // 跨格模型命中点所在的方格已在模型所属方格之外，放置目标就是该方格。
                if (Cell == BestOwner) O.PlacementIndex[A]+=BestN[A]>=0?1:-1;
                return O;
            }
        }
        if(Exit>=Limit)break;const double Boundary=FMath::Min3(Next.X,Next.Y,Next.Z);
        for(int32 A=0;A<3;++A)if(Next[A]<=Boundary+1e-10){Cell[A]+=Step[A];Next[A]+=Delta[A];}
        if(!VoxelCoord::IsValid(Cell)){O.Status=EVoxelTraceStatus::Invalid;return O;}Enter=Boundary;
    }
    return O;
}
