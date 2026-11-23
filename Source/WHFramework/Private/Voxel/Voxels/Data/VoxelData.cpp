#include "Voxel/Voxels/Data/VoxelData.h"
#include "Ability/Inventory/InventoryItemTypes.h"
#include "Ability/Inventory/InventoryPickupActor.h"
#include "Voxel/Save/VoxelBlockEntityCodec.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
bool FVoxelBakedFaceRef::ToRuntime(FVoxelRuntimeFaceRef&O)const
{
    if(Bank<0||Bank>65535||Layer<0||Layer>65535||Frames<1||Frames>256||FPS<0||FPS>60||Layer+Frames>65536)return false;
    O={uint16(Bank),uint16(Layer),uint16(Frames),uint16(FPS)};return true;
}
UVoxelData::UVoxelData()
{
    Type=TEXT("Voxel");MaxCount=64;MaxLevel=0;
}
void UVoxelData::OnInitialize_Implementation(){Super::OnInitialize_Implementation();}
void UVoxelData::OnReset_Implementation(){Super::OnReset_Implementation();}
FInventoryItemDefinition UVoxelData::BuildInventoryDefinition() const
{
    FInventoryItemDefinition Definition = Super::BuildInventoryDefinition();
    // Registration describes generation, not permission to place an inventory item.
    // An explicitly placeable voxel item targets its own registered voxel definition.
    if(Definition.UsePolicy == EInventoryUsePolicy::PlaceVoxel && bRegisterBlock &&
        !BlockName.IsNone() && BlockName != TEXT("core:air"))
    {
        Definition.PlaceableVoxelId = Definition.ItemId;
    }
    return Definition;
}
bool UVoxelData::ValidateDefinition(bool Render,FString&E)const
{
    if(!bRegisterBlock){E.Reset();return true;}
    const FString N=BlockName.ToString();
    if(BlockName.IsNone()||!N.Contains(TEXT(":"))||N!=N.ToLower()||N==TEXT("core:air")){E=TEXT("Invalid stable block name");return false;}
    for(TCHAR C:N)if(!((C>='a'&&C<='z')||(C>='0'&&C<='9')||C==':'||C=='_'||C=='/'||C=='.'||C=='-')){E=TEXT("Block name must be lowercase ASCII");return false;}
    if(uint8(Shape)>uint8(EVoxelShapeKind::Custom)||uint8(RenderGroup)>uint8(EVoxelRenderGroup::Emissive)||
       BreakMilliseconds<0||BreakMilliseconds>600000||DropCount<0||DropCount>64||EntityKind<0||EntityKind>65535||EntityVariant<0||EntityVariant>255)
    {E=TEXT("Invalid voxel definition range");return false;}
    if(Shape==EVoxelShapeKind::Fluid&&bSolid)
    {E=TEXT("This non-cube shape must use bSolid=false");return false;}
    if (EntityKind == 0 && EntityVariant != 0)
    {
        E = TEXT("An entity variant requires a registered entity kind");
        return false;
    }
	for (const FVoxelBakedModelSection& Section : BakedModel)
	{
		const int32 VertexCount = Section.PositionsCm.Num();
		if (VertexCount == 0 || Section.Normals.Num() != VertexCount || Section.UVs.Num() != VertexCount ||
			Section.VertexColors.Num() != VertexCount ||
			Section.Indices.IsEmpty() || Section.Indices.Num() % 3 != 0 ||
			Section.Indices.ContainsByPredicate([VertexCount](int32 Index) { return Index < 0 || Index >= VertexCount; }))
		{
			E = TEXT("Published voxel model has invalid vertex or triangle data");
			return false;
		}
		for (int32 Index = 0; Index < VertexCount; ++Index)
		{
			const FLinearColor& Color = Section.VertexColors[Index];
			if (Section.PositionsCm[Index].ContainsNaN() || Section.Normals[Index].ContainsNaN() ||
				!FMath::IsFinite(Section.UVs[Index].X) || !FMath::IsFinite(Section.UVs[Index].Y) ||
				!FMath::IsFinite(Color.R) || !FMath::IsFinite(Color.G) || !FMath::IsFinite(Color.B) || !FMath::IsFinite(Color.A))
			{
				E = TEXT("Published voxel model contains non-finite vertex data");
				return false;
			}
		}
	}
	if ((Shape == EVoxelShapeKind::Custom) != !BakedModel.IsEmpty() ||
		(Shape == EVoxelShapeKind::Custom && (!BakedModelBuildId.IsValid() || ModelOffsetCm.ContainsNaN())))
	{
		E = TEXT("Custom mesh shape requires published voxel model geometry");
		return false;
	}
    if (EntityKind != 0)
    {
        FVoxelBlockEntityState Entity;
        if (!FVoxelBlockEntityCodec::MakeDefault(static_cast<uint16>(EntityKind), Entity, EntityVariant) ||
            !FVoxelBlockEntityCodec::Validate(Entity))
        {
            E = TEXT("Voxel entity kind or variant is not supported by its registered codec");
            return false;
        }
    }
    if (Shape != EVoxelShapeKind::Custom)
    {
        for (uint8 Face = 0; Face < 6; ++Face)
        {
            const FVoxelFaceTexture& Material = FaceMaterials.Get(Face);
            if (Material.ShadingMode != EVoxelFaceShadingMode::PaletteColor) continue;
            const FLinearColor& Color = Material.PaletteColor;
            if ((RenderGroup != EVoxelRenderGroup::Opaque && RenderGroup != EVoxelRenderGroup::Foliage) ||
                Material.FrameCount != 1 || Material.FramesPerSecond != 0 ||
                !FMath::IsFinite(Color.R) || !FMath::IsFinite(Color.G) || !FMath::IsFinite(Color.B) ||
                Color.R < 0.f || Color.R > 1.f || Color.G < 0.f || Color.G > 1.f || Color.B < 0.f || Color.B > 1.f)
            {
                E = TEXT("Palette faces require an opaque or foliage static block and finite unit-range color");
                return false;
            }
        }
    }
    if(Render)
    {
        if(BakeVersion!=3||BakedFaces.Num()!=6)
        {E=TEXT("Missing texture-array bake version 3");return false;}
        FVoxelRuntimeFaceRef R;for(const auto&F:BakedFaces)if(!F.ToRuntime(R)){E=TEXT("Invalid baked face");return false;}
		if (!BakedModel.IsEmpty() && (BakedModelFaceVersion != 1 || !BakedModelFace.ToRuntime(R) || R.Frames != 1 || R.FPS != 0))
		{E=TEXT("Missing baked voxel model color slice");return false;}
		if (Shape == EVoxelShapeKind::Custom)
		{
			FVoxelRuntimeFaceRef ModelFace;
			if (!BakedModelFace.ToRuntime(ModelFace))
			{
				E = TEXT("Custom voxel model color slice is invalid");
				return false;
			}
			for (const FVoxelBakedFaceRef& Face : BakedFaces)
			{
				FVoxelRuntimeFaceRef ProxyFace;
				if (!Face.ToRuntime(ProxyFace) || ProxyFace.Bank != ModelFace.Bank || ProxyFace.Layer != ModelFace.Layer ||
					ProxyFace.Frames != ModelFace.Frames || ProxyFace.FPS != ModelFace.FPS)
				{
					E = TEXT("Custom voxel proxy faces must use the baked model color slice");
					return false;
				}
			}
		}
		for (const FVoxelBakedModelSection& Section : BakedModel)
		{
			if (Section.BakedMaterialBank < 0 || Section.BakedMaterialBank > 65535 ||
				uint8(Section.BakedRenderGroup) > uint8(EVoxelRenderGroup::Emissive))
			{E=TEXT("Missing baked voxel model material");return false;}
		}
    }
    E.Reset();return true;
}

