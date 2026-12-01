#include "Voxel/Runtime/VoxelRegistry.h"
#include "Engine/StaticMesh.h"
#include "Voxel/Runtime/VoxelBlockState.h"
#include "Voxel/Voxels/Data/VoxelData.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Serialization/VoxelBinaryCodec.h"
const FVoxelRuntimeDefinition* FVoxelRegistrySnapshot::Find(uint16 T)const
{return Definitions.IsValidIndex(T)?&Definitions[T]:nullptr;}
const FVoxelRuntimeDefinition* FVoxelRegistrySnapshot::Find(FName N)const
{const uint16*T=Names.Find(N);return T?Find(*T):nullptr;}
const FVoxelRuntimeDefinition* FVoxelRegistrySnapshot::Find(const FPrimaryAssetId&A)const
{const uint16*T=Assets.Find(A);return T?Find(*T):nullptr;}
bool FVoxelRegistrySnapshot::IsValid(FVoxelBlockState S)const
{
    if(S.TypeId==0)return S.State==0;const auto*D=Find(S.TypeId);
    return D&&FVoxelShapeRegistry::IsValidState(D->Shape,S.State);
}
bool FVoxelRegistrySnapshot::GetCustomModelPaddingCells(const int32 BlockSizeCm, int32& OutPadding, FString& OutError) const
{
	OutPadding = 0;
	OutError.Reset();
	if (!CustomModelBoundsCm.IsValid) return true;
	if (BlockSizeCm <= 0)
	{
		OutError = TEXT("InvalidRequest: block size for custom model streaming bounds");
		return false;
	}
	const FVector Origin(0.5, 0.5, 0.0);
	const FVector Minimum = Origin + CustomModelBoundsCm.Min / BlockSizeCm;
	const FVector Maximum = Origin + CustomModelBoundsCm.Max / BlockSizeCm;
	double Padding = 0.0;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		Padding = FMath::Max3(Padding, -Minimum[Axis], Maximum[Axis] - 1.0);
	}
	// 保护区使用球形或圆柱形距离；三个轴的最远越界可以同时发生。
	Padding *= FMath::Sqrt(3.0);
	if (!FMath::IsFinite(Padding) || Padding > MAX_int32 / 4)
	{
		OutError = TEXT("Oversized: custom model streaming bounds");
		return false;
	}
	OutPadding = FMath::CeilToInt(Padding);
	OutError.Reset();
	return true;
}

bool FVoxelRegistrySnapshot::GetCustomModelOwnerRange(const FBox& InWorldBounds, const double InBlockSizeCm,
	FIntVector& OutMin, FIntVector& OutMax) const
{
	if (!CustomModelBoundsCm.IsValid || !InWorldBounds.IsValid || !FMath::IsFinite(InBlockSizeCm) || InBlockSizeCm <= 0.0)
	{
		return false;
	}
	const FVector Origin(0.5, 0.5, 0.0);
	const FVector RelativeMin = Origin + CustomModelBoundsCm.Min / InBlockSizeCm;
	const FVector RelativeMax = Origin + CustomModelBoundsCm.Max / InBlockSizeCm;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const double First = InWorldBounds.Min[Axis] / InBlockSizeCm - RelativeMax[Axis] - 1.e-9;
		const double Last = InWorldBounds.Max[Axis] / InBlockSizeCm - RelativeMin[Axis] + 1.e-9;
		constexpr double WorldMin = -VoxelBlock::MaxAbsCoordinate;
		constexpr double WorldMax = VoxelBlock::MaxAbsCoordinate - 1;
		if (!FMath::IsFinite(First) || !FMath::IsFinite(Last) || Last < WorldMin || First > WorldMax)
		{
			return false;
		}
		OutMin[Axis] = FMath::CeilToInt(FMath::Max(First, WorldMin));
		OutMax[Axis] = FMath::FloorToInt(FMath::Min(Last, WorldMax));
		if (OutMin[Axis] > OutMax[Axis]) return false;
	}
	return true;
}

bool FVoxelRegistry::Build(const TArray<UVoxelData*>&In,bool Render,FString&E)
{
    check(IsInGameThread());if(In.Num()>65535){E=TEXT("Too many voxel types");return false;}
    TArray<UVoxelData*> Sorted;for(auto*A:In)if(A&&A->bRegisterBlock)Sorted.Add(A);
    for(UVoxelData*D:Sorted)if(!D||!D->ValidateDefinition(Render,E))return false;
    Sorted.Sort([](const UVoxelData&A,const UVoxelData&B){return A.BlockName.ToString().Compare(B.BlockName.ToString(),ESearchCase::CaseSensitive)<0;});
    auto R=MakeShared<FVoxelRegistrySnapshot,ESPMode::ThreadSafe>();
    FVoxelRuntimeDefinition Air;Air.BlockName=TEXT("core:air");Air.bReplaceable=true;Air.bBreakable=false;Air.DropCount=0;
    R->Definitions.Add(Air);R->Names.Add(Air.BlockName,0);
    FVoxelByteWriter W(32*1024*1024);W.U32(4);W.U32(uint32(Sorted.Num()));
    const uint64 SuperflatSupportHash = VoxelBinary::Mix64(0x53464C4F4F523031ull);
    for(UVoxelData*A:Sorted)
    {
        if(R->Names.Contains(A->BlockName)||R->Assets.Contains(A->GetPrimaryAssetId())){E=TEXT("Duplicate name or asset");return false;}
        FVoxelRuntimeDefinition D;D.TypeId=uint16(R->Definitions.Num());D.BlockName=A->BlockName;D.AssetID=A->GetPrimaryAssetId();
        D.DropAssetID=A->DropAssetID.IsValid()?A->DropAssetID:D.AssetID;D.DropCount=A->DropCount;D.EntityKind=uint16(A->EntityKind);D.EntityVariant=uint8(A->EntityVariant);
        D.Shape=A->Shape;D.RenderGroup=A->RenderGroup;D.bSolid=A->bSolid;D.bOccludes=A->bOccludes;D.bReplaceable=A->bReplaceable;
		D.bRequiresFloorSupport = A->bRequiresFloorSupport;
        D.bBreakable=A->bBreakable;D.BreakMilliseconds=A->BreakMilliseconds;
		D.BakedModel = A->BakedModel;
		if (Render && A->Shape == EVoxelShapeKind::Custom)
		{
			if (!A->WorldRenderMesh.LoadSynchronous())
			{
				E = TEXT("Missing published static mesh for instanced voxel: ") + A->GetPathName();
				return false;
			}
			D.WorldRenderMesh = A->WorldRenderMesh.ToSoftObjectPath();
		}
		D.ModelOffsetCm = A->ModelOffsetCm;
		for (const FVoxelBakedModelSection& Section : D.BakedModel)
		{
			for (const FVector& Position : Section.PositionsCm) D.ModelBoundsCm += Position + D.ModelOffsetCm;
		}
		if (D.ModelBoundsCm.IsValid) R->CustomModelBoundsCm += D.ModelBoundsCm;
		if (Render)
		{
			for (uint8 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
			{
				if (!A->BakedFaces[FaceIndex].ToRuntime(D.Faces[FaceIndex])) return false;
				if (A->Shape != EVoxelShapeKind::Custom)
				{
					const FVoxelFaceTexture& Source = A->FaceMaterials.Get(FaceIndex);
					D.Faces[FaceIndex].Tint = Source.ShadingMode == EVoxelFaceShadingMode::PaletteColor ?
						Source.PaletteColor : FLinearColor::White;
				}
			}
		}
        R->Definitions.Add(D);R->Names.Add(D.BlockName,D.TypeId);R->Assets.Add(D.AssetID,D.TypeId);
        W.U16(D.TypeId);W.String(D.BlockName.ToString());W.String(D.AssetID.ToString());W.String(D.DropAssetID.ToString());
        W.U8(uint8(D.Shape));W.U8(uint8(D.RenderGroup));W.U8(D.bSolid);W.U8(D.bOccludes);W.U8(D.bReplaceable);W.U8(D.bBreakable);
		W.U8(D.bRequiresFloorSupport);
		if (D.Shape == EVoxelShapeKind::Custom)
		{
			W.Guid(A->BakedModelBuildId);
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				uint64 Bits = 0;
				const double Offset = D.ModelOffsetCm[Axis];
				FMemory::Memcpy(&Bits, &Offset, sizeof(Bits));
				W.U64(Bits);
			}
		}
        W.I32(D.BreakMilliseconds);W.I32(D.DropCount);W.U16(D.EntityKind);W.U8(D.EntityVariant);
    }
    for (const FVoxelRuntimeDefinition& Definition : R->Definitions)
    {
        if (Definition.DropCount > 0 && Definition.DropAssetID.PrimaryAssetType == FPrimaryAssetType(TEXT("Voxel")) &&
            !R->Assets.Contains(Definition.DropAssetID))
        {
            E = TEXT("Voxel drops require a registered voxel asset");
            return false;
        }
    }
    TArray<uint8>B;if(!W.Finish(B)){E=TEXT("Registry canonical size exceeded");return false;}R->Hash=VoxelBinary::Hash(B);
    R->SuperflatSupportHash = SuperflatSupportHash == 0 ? 1 : SuperflatSupportHash;
    Published=R;E.Reset();return true;
}
