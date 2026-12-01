#include "Voxel/Chunks/VoxelSectionKey.h"
int32 VoxelCoord::FloorDiv(int32 V,int32 D)
{
    check(D>0); const int32 Q=V/D; return Q-(V%D<0 ? 1 : 0);
}
bool VoxelCoord::IsValid(const FIntVector& P)
{
    const int64 M=VoxelBlock::MaxAbsCoordinate;
    return int64(P.X)>=-M&&int64(P.X)<M&&int64(P.Y)>=-M&&int64(P.Y)<M&&int64(P.Z)>=-M&&int64(P.Z)<M;
}
FVoxelSectionKey VoxelCoord::Section(const FIntVector& P)
{
    constexpr int32 Side = VoxelBlock::Size;
    return {FloorDiv(P.X, Side), FloorDiv(P.Y, Side), FloorDiv(P.Z, Side)};
}
FIntVector VoxelCoord::Origin(const FVoxelSectionKey& K)
{
    constexpr int32 Side = VoxelBlock::Size;
    check(int64(K.X) * Side >= MIN_int32 && int64(K.X) * Side <= MAX_int32);
    check(int64(K.Y) * Side >= MIN_int32 && int64(K.Y) * Side <= MAX_int32);
    check(int64(K.Z) * Side >= MIN_int32 && int64(K.Z) * Side <= MAX_int32);
    return FIntVector(K.X * Side, K.Y * Side, K.Z * Side);
}
FIntVector VoxelCoord::Local(const FIntVector& P)
{
    return P - Origin(Section(P));
}
uint16 VoxelCoord::Linear(const FIntVector& L)
{
    constexpr int32 Side = VoxelBlock::Size;
    check(L.GetMin() >= 0 && L.GetMax() < Side);
    return uint16(L.X + Side * (L.Y + Side * L.Z));
}
FIntVector VoxelCoord::Unlinear(const uint16 I)
{
    constexpr int32 Side = VoxelBlock::Size;
    check(I < VoxelBlock::Volume);
    return FIntVector(I % Side, (I / Side) % Side, I / (Side * Side));
}
FIntVector VoxelCoord::Direction(uint8 F)
{
    check(F<6); FIntVector D(0,0,0); D[F/2]=(F%2==0?1:-1); return D;
}
FVoxelSectionKey VoxelCoord::Neighbor(const FVoxelSectionKey& K,uint8 F)
{
    const FIntVector D=Direction(F); return {K.X+D.X,K.Y+D.Y,K.Z+D.Z};
}
bool VoxelCoord::FromWorld(const FVector& P,double S,FIntVector& O)
{
    if(!FMath::IsFinite(S)||S<=0||P.ContainsNaN())return false;
    FVector G=P/S; const double M=VoxelBlock::MaxAbsCoordinate;
    if(!FMath::IsFinite(G.X)||!FMath::IsFinite(G.Y)||!FMath::IsFinite(G.Z)||
       G.X<-M||G.X>=M||G.Y<-M||G.Y>=M||G.Z<-M||G.Z>=M)return false;
    O=FIntVector(FMath::FloorToInt(G.X),FMath::FloorToInt(G.Y),FMath::FloorToInt(G.Z));return true;
}
FVector VoxelCoord::ToWorld(const FIntVector& P,double S)
{ return FVector(double(P.X)*S,double(P.Y)*S,double(P.Z)*S); }
bool VoxelCoord::IsValidSection(const FVoxelSectionKey& K,int32 MinZ,int32 MaxZ)
{
    constexpr int64 Side = VoxelBlock::Size;
    constexpr int64 Limit = VoxelBlock::MaxAbsCoordinate;
    const int64 X = int64(K.X) * Side;
    const int64 Y = int64(K.Y) * Side;
    const int64 Z = int64(K.Z) * Side;
    return MinZ < MaxZ && X >= -Limit && X + Side <= Limit && Y >= -Limit && Y + Side <= Limit &&
        Z >= -Limit && Z + Side <= Limit && Z < MaxZ && Z + Side > MinZ;
}
