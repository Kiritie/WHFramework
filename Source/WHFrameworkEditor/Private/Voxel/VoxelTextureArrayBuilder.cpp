#include "Voxel/VoxelTextureArrayBuilder.h"
#include "Voxel/VoxelEditorAssetIO.h"
#include "Voxel/VoxelMaterialBuilder.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Voxels/Data/VoxelData.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#include "Voxel/Serialization/VoxelBinaryCodec.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "MaterialEditingLibrary.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "ImageCore.h"
#include "Misc/PackageName.h"
namespace
{
	void AddModelFoliageWind(UMaterial& Material)
	{
		auto* UV = CastChecked<UMaterialExpressionTextureCoordinate>(UMaterialEditingLibrary::CreateMaterialExpression(&Material, UMaterialExpressionTextureCoordinate::StaticClass()));
		UV->CoordinateIndex = 2;
		auto* Time = CastChecked<UMaterialExpressionTime>(UMaterialEditingLibrary::CreateMaterialExpression(&Material, UMaterialExpressionTime::StaticClass()));
		auto* Position = CastChecked<UMaterialExpressionWorldPosition>(UMaterialEditingLibrary::CreateMaterialExpression(&Material, UMaterialExpressionWorldPosition::StaticClass()));
		auto* Wind = CastChecked<UMaterialExpressionCustom>(UMaterialEditingLibrary::CreateMaterialExpression(&Material, UMaterialExpressionCustom::StaticClass()));
		Wind->OutputType = CMOT_Float3;
		Wind->Description = TEXT("Voxel model foliage wind");
		Wind->Code = TEXT("float a=sin(T*1.8+P.x*0.008+P.y*0.006)*UV.y*3.0; return float3(a,a*0.3,0);");
		FCustomInput& UVInput = Wind->Inputs.AddDefaulted_GetRef();
		UVInput.InputName = TEXT("UV");
		UVInput.Input.Connect(0, UV);
		FCustomInput& TimeInput = Wind->Inputs.AddDefaulted_GetRef();
		TimeInput.InputName = TEXT("T");
		TimeInput.Input.Connect(0, Time);
		FCustomInput& PositionInput = Wind->Inputs.AddDefaulted_GetRef();
		PositionInput.InputName = TEXT("P");
		PositionInput.Input.Connect(0, Position);
		UMaterialEditingLibrary::ConnectMaterialProperty(Wind, TEXT(""), MP_WorldPositionOffset);
		Material.TwoSided = true;
		Material.PostEditChange();
	}
    struct FSource
    {
        FString Key;FVoxelFaceTexture Face;EVoxelRenderGroup Group;
        TArray<uint8> Pixels;FVoxelBakedFaceRef Baked;
    };
	struct FModelMaterial
	{
		EVoxelRenderGroup Group = EVoxelRenderGroup::Opaque;
		FVoxelAssetPalette Palette;
		bool bFoliageWind = false;
		int32 Bank = -1;
	};
	struct FModelMaterialRef
	{
		EVoxelRenderGroup Group = EVoxelRenderGroup::Opaque;
		int32 Bank = -1;
	};
	bool SameModelMaterial(const FModelMaterial& Entry, const EVoxelRenderGroup Group, const FVoxelAssetPalette& Palette, const bool bFoliageWind)
	{
		if (Entry.Group != Group) return false;
		if (!Entry.Palette.Material.IsNull() || !Palette.Material.IsNull())
			return !Entry.Palette.Material.IsNull() && Entry.Palette.Material == Palette.Material;
		if (Entry.bFoliageWind != bFoliageWind) return false;
		return Entry.Palette.Surface == Palette.Surface && Entry.Palette.Roughness == Palette.Roughness &&
			Entry.Palette.Metallic == Palette.Metallic && Entry.Palette.Emissive == Palette.Emissive;
	}
    FString KeyOf(EVoxelRenderGroup Group,const FVoxelFaceTexture& F)
    {return F.ShadingMode==EVoxelFaceShadingMode::PaletteColor?
        FString::Printf(TEXT("%u|palette-white"),uint8(Group)):
        FString::Printf(TEXT("%u|%s|%d|%d"),uint8(Group),*F.Texture.ToSoftObjectPath().ToString(),F.FrameCount,F.FramesPerSecond);}
    bool ReadFrames(FSource& S,int32 Tile,FString& Error)
    {
        if(S.Face.ShadingMode==EVoxelFaceShadingMode::PaletteColor)
        {
            S.Pixels.Init(255,Tile*Tile*4);
            return true;
        }
        UTexture2D* T=S.Face.Texture.LoadSynchronous();
        if(!T||!T->Source.IsValid()||S.Face.FrameCount<1||S.Face.FrameCount>256||S.Face.FramesPerSecond<0||S.Face.FramesPerSecond>60)
        {Error=TEXT("Invalid source texture: ")+S.Key;return false;}
        const int64 SourceX=T->Source.GetSizeX(),SourceY=T->Source.GetSizeY();
        if(SourceX<=0||SourceX>4096||SourceY<=0||SourceY>1048576||SourceX*SourceY*4>64ll*1024*1024)
        {Error=TEXT("Source texture decoded pixels exceed 64 MiB: ")+S.Key;return false;}
        FImage Image,BGRA;
        if(!T->Source.GetMipImage(Image,0)||Image.NumSlices!=1||Image.SizeX<=0||Image.SizeX>4096||Image.SizeY!=int64(Image.SizeX)*S.Face.FrameCount)
        {Error=TEXT("Texture must be a square tile or declared vertical frame strip: ")+S.Key;return false;}
        Image.CopyTo(BGRA,ERawImageFormat::BGRA8,EGammaSpace::sRGB);
        S.Pixels.SetNumUninitialized(Tile*Tile*4*S.Face.FrameCount);
        const int32 W=BGRA.SizeX;
        for(int32 F=0;F<S.Face.FrameCount;++F)for(int32 Y=0;Y<Tile;++Y)for(int32 X=0;X<Tile;++X)
        {
            const int64 Src=(int64(F*W+(Y*W/Tile))*W+X*W/Tile)*4;
            const int64 Dst=(int64(F*Tile+Y)*Tile+X)*4;
            FMemory::Memcpy(S.Pixels.GetData()+Dst,BGRA.RawData.GetData()+Src,4);
        }
        return true;
    }
}
bool FVoxelTextureArrayBuilder::Build(const TArray<UVoxelData*>& Assets,UVoxelMaterialSet& Set,const FVoxelArrayBuildOptions& O,FString& Error)
{
    check(IsInGameThread());Error.Reset();
    if(Assets.IsEmpty()||!FPackageName::IsValidLongPackageName(O.TextureOutputRoot)||!FPackageName::IsValidLongPackageName(O.MaterialOutputRoot)||
       O.TextureOutputRoot.Equals(O.MaterialOutputRoot,ESearchCase::IgnoreCase)||
       O.TextureOutputRoot.StartsWith(O.MaterialOutputRoot+TEXT("/"),ESearchCase::IgnoreCase)||
       O.MaterialOutputRoot.StartsWith(O.TextureOutputRoot+TEXT("/"),ESearchCase::IgnoreCase)||
       O.TileSize<4||O.TileSize>256||!FMath::IsPowerOfTwo(O.TileSize)||O.MaxSlicesPerBank<1||O.MaxSlicesPerBank>2048)
    {Error=TEXT("Invalid array builder options");return false;}
    TArray<FSource> Sources;TMap<FString,int32> Lookup;TSet<FName> Names;
    for(UVoxelData* A:Assets)
    {
        if(!A||!A->ValidateDefinition(false,Error)||Names.Contains(A->BlockName))
        {if(Error.IsEmpty())Error=TEXT("Duplicate or invalid block asset");return false;}
        Names.Add(A->BlockName);
		if (A->Shape != EVoxelShapeKind::Custom)
		{
			for (uint8 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
			{
				const FVoxelFaceTexture& Face = A->FaceMaterials.Get(FaceIndex);
				const FString Key = KeyOf(A->RenderGroup, Face);
				if (Face.FrameCount > O.MaxSlicesPerBank)
				{
					Error = TEXT("Animation exceeds bank slice limit: ") + Key;
					return false;
				}
				if (!Lookup.Contains(Key))
				{
					FSource Source;
					Source.Key = Key;
					Source.Face = Face;
					Source.Group = A->RenderGroup;
					Lookup.Add(Key, Sources.Add(MoveTemp(Source)));
				}
			}
		}
		if (!A->BakedModel.IsEmpty())
		{
			FVoxelFaceTexture White;
			White.ShadingMode = EVoxelFaceShadingMode::PaletteColor;
			const FString Key = KeyOf(A->RenderGroup, White);
			if (!Lookup.Contains(Key))
			{
				FSource Source;
				Source.Key = Key;
				Source.Face = White;
				Source.Group = A->RenderGroup;
				Lookup.Add(Key, Sources.Add(MoveTemp(Source)));
			}
		}
    }
    Sources.Sort([](const FSource&A,const FSource&B){return A.Key<B.Key;});Lookup.Reset();
    uint64 TotalNormalizedBytes=0;
    for(int32 I=0;I<Sources.Num();++I)
    {
        TotalNormalizedBytes+=uint64(O.TileSize)*O.TileSize*4*Sources[I].Face.FrameCount;
        if(TotalNormalizedBytes>512ull*1024*1024)
        {Error=TEXT("Normalized texture source set exceeds 512 MiB; reduce tile/frame input");return false;}
        if(!ReadFrames(Sources[I],O.TileSize,Error))return false;
        Lookup.Add(Sources[I].Key,I);
    }
    // All pixel validation completes before published assets are modified.
    const FString BuildName=TEXT("/Build_")+FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString TextureBuildRoot=O.TextureOutputRoot+BuildName;
    const FString MaterialBuildRoot=O.MaterialOutputRoot+BuildName;
    TArray<FVoxelMaterialBank> Banks;TMap<uint8,UMaterial*> Masters;
    int32 Cursor=0;
    while(Cursor<Sources.Num())
    {
        const EVoxelRenderGroup G=Sources[Cursor].Group;
        uint32 Bank=0;
        while(Cursor<Sources.Num()&&Sources[Cursor].Group==G)
        {
            if(Bank>65535){Error=TEXT("Texture group exceeds 65536 banks");return false;}
            TArray<uint8> Pixels;int32 Count=0;
            while(Cursor<Sources.Num()&&Sources[Cursor].Group==G&&Count+Sources[Cursor].Face.FrameCount<=O.MaxSlicesPerBank)
            {
                auto& S=Sources[Cursor++];S.Baked.Bank=Bank;S.Baked.Layer=Count;S.Baked.Frames=S.Face.FrameCount;S.Baked.FPS=S.Face.FramesPerSecond;
                Count+=S.Face.FrameCount;Pixels.Append(S.Pixels);
            }
            const FString Stem=FString::Printf(TEXT("/G%u_B%u"),uint8(G),Bank);
            auto* Array=Cast<UTexture2DArray>(FVoxelEditorAssetIO::LoadOrCreate(UTexture2DArray::StaticClass(),TextureBuildRoot+Stem+TEXT("_Array"),Error));
            if(!Array)return false;
            Array->SRGB=true;Array->CompressionSettings=TC_Default;Array->MipGenSettings=TMGS_FromTextureGroup;
            Array->Filter=TF_Nearest;Array->AddressX=TA_Wrap;Array->AddressY=TA_Wrap;Array->AddressZ=TA_Clamp;
            Array->Source.Init(O.TileSize,O.TileSize,Count,1,TSF_BGRA8,Pixels.GetData());
            Array->PostEditChange();if(!FVoxelEditorAssetIO::Save(Array,Error))return false;
            UMaterial*& Master=Masters.FindOrAdd(uint8(G));
            if(!Master)Master=FVoxelMaterialBuilder::BuildMaster(MaterialBuildRoot+FString::Printf(TEXT("/M_G%u"),uint8(G)),G,Array,Error);
            if(!Master)return false;
            auto* MI=FVoxelMaterialBuilder::BuildInstance(MaterialBuildRoot+Stem+TEXT("_MI"),Master,Array,Error);if(!MI)return false;
            FVoxelMaterialBank B;B.Group=G;B.Bank=Bank++;B.SliceCount=Count;B.Textures=Array;B.Material=MI;Banks.Add(B);
        }
    }
	// Authored model sections use their own palette material semantics. Banks share
	// equal materials across all definitions, while vertex colors retain palette color.
	TArray<FModelMaterial> ModelMaterials;
	TMap<UVoxelData*, TArray<FModelMaterialRef>> ModelRefs;
	for (UVoxelData* Asset : Assets)
	{
		TArray<FModelMaterialRef>& Refs = ModelRefs.Add(Asset);
		Refs.Reserve(Asset->BakedModel.Num());
		for (const FVoxelBakedModelSection& Section : Asset->BakedModel)
		{
			FVoxelAssetPalette Palette;
			Palette.Surface = static_cast<EVoxelAssetSurface>(Section.Surface);
			Palette.Roughness = Section.Roughness;
			Palette.Metallic = Section.Metallic;
			Palette.Emissive = Section.Emissive;
			Palette.Material = Section.Material;
			if (Section.Surface > uint8(EVoxelAssetSurface::Translucent) || !FMath::IsFinite(Palette.Roughness) ||
				!FMath::IsFinite(Palette.Metallic) || !FMath::IsFinite(Palette.Emissive))
			{ Error = TEXT("Invalid authored voxel material parameters"); return false; }
			UMaterialInterface* Existing = Palette.Material.IsNull() ? nullptr : Palette.Material.LoadSynchronous();
			if (!Palette.Material.IsNull() && (!Existing || Existing->GetOutermost()->IsDirty()))
			{ Error = TEXT("An authored voxel material is missing or has unsaved changes"); return false; }
			EVoxelRenderGroup Group = Asset->RenderGroup;
			if ((!Existing && Palette.Surface == EVoxelAssetSurface::Translucent) || (Existing &&
				(Existing->GetBlendMode() == BLEND_Translucent || Existing->GetBlendMode() == BLEND_Additive ||
				 Existing->GetBlendMode() == BLEND_Modulate || Existing->GetBlendMode() == BLEND_AlphaComposite)))
				Group = EVoxelRenderGroup::Translucent;
			else if (Existing && Existing->GetBlendMode() == BLEND_Masked && Group != EVoxelRenderGroup::Foliage)
				Group = EVoxelRenderGroup::Masked;
			const bool bFoliageWind = Asset->RenderGroup == EVoxelRenderGroup::Foliage;
			FModelMaterial* Match = ModelMaterials.FindByPredicate([&](const FModelMaterial& Entry)
				{ return SameModelMaterial(Entry, Group, Palette, bFoliageWind); });
			if (!Match)
			{
				int32 NextBank = 0;
				for (const FVoxelMaterialBank& Bank : Banks)
					if (Bank.Group == Group) NextBank = FMath::Max(NextBank, Bank.Bank + 1);
				if (NextBank > 65535) { Error = TEXT("Voxel model material banks exceed the limit"); return false; }
				UMaterialInterface* Material = Existing;
				if (!Material)
				{
					const FString Name = FString::Printf(TEXT("M_Model_%d"), ModelMaterials.Num());
					UPackage* Package = CreatePackage(*(MaterialBuildRoot + TEXT("/") + Name));
					if (!Package) { Error = TEXT("Cannot create a voxel model material package"); return false; }
					Material = FVoxelAssetBaker::CreateMaterial(Palette, Package, FName(*Name), true, Error);
					if (!Material) return false;
					if (bFoliageWind) AddModelFoliageWind(*CastChecked<UMaterial>(Material));
					FAssetRegistryModule::AssetCreated(Material);
					Material->MarkPackageDirty();
					if (!FVoxelEditorAssetIO::Save(Material, Error)) return false;
				}
				FVoxelFaceTexture White;
				White.ShadingMode = EVoxelFaceShadingMode::PaletteColor;
				const FVoxelBakedFaceRef& WhiteRef = Sources[Lookup.FindChecked(KeyOf(Asset->RenderGroup, White))].Baked;
				const FVoxelMaterialBank* WhiteBank = Banks.FindByPredicate([&](const FVoxelMaterialBank& Bank)
					{ return Bank.Group == Asset->RenderGroup && Bank.Bank == WhiteRef.Bank; });
				if (!WhiteBank) { Error = TEXT("Missing voxel model texture bank"); return false; }
				FVoxelMaterialBank NewBank;
				NewBank.Group = Group;
				NewBank.Bank = NextBank;
				NewBank.SliceCount = WhiteBank->SliceCount;
				NewBank.Textures = WhiteBank->Textures;
				NewBank.Material = Material;
				NewBank.bModelMaterial = true;
				Banks.Add(NewBank);
				FModelMaterial& Added = ModelMaterials.AddDefaulted_GetRef();
				Added.Group = Group;
				Added.Palette = Palette;
				Added.bFoliageWind = bFoliageWind;
				Added.Bank = NextBank;
				Match = &Added;
			}
			Refs.Add({Match->Group, Match->Bank});
		}
	}
    // Resource generation is complete. The following saves form a source-control batch, not an OS transaction.
    for(UVoxelData* A:Assets)
    {
		A->Modify();A->BakedFaces.Reset();
		if (A->Shape == EVoxelShapeKind::Custom)
		{
			FVoxelFaceTexture White;
			White.ShadingMode = EVoxelFaceShadingMode::PaletteColor;
			const FVoxelBakedFaceRef& ProxyFace = Sources[Lookup.FindChecked(KeyOf(A->RenderGroup, White))].Baked;
			for (uint8 FaceIndex = 0; FaceIndex < 6; ++FaceIndex) A->BakedFaces.Add(ProxyFace);
		}
		else
		{
			for (uint8 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
			{
				const FVoxelFaceTexture& Face = A->FaceMaterials.Get(FaceIndex);
				A->BakedFaces.Add(Sources[Lookup.FindChecked(KeyOf(A->RenderGroup, Face))].Baked);
			}
		}
		if (!A->BakedModel.IsEmpty())
		{
			const TArray<FModelMaterialRef>& Refs = ModelRefs.FindChecked(A);
			for (int32 Index = 0; Index < A->BakedModel.Num(); ++Index)
			{
				A->BakedModel[Index].BakedRenderGroup = Refs[Index].Group;
				A->BakedModel[Index].BakedMaterialBank = Refs[Index].Bank;
			}
			FVoxelFaceTexture White;
			White.ShadingMode = EVoxelFaceShadingMode::PaletteColor;
			A->BakedModelFace = Sources[Lookup.FindChecked(KeyOf(A->RenderGroup, White))].Baked;
			A->BakedModelFaceVersion = 1;
		}
		else
		{
			A->BakedModelFaceVersion = 0;
		}
        A->BakeVersion=3;
    }
    Set.Modify();Set.Banks=MoveTemp(Banks);Set.BakeVersion=3;
    for(UVoxelData* A:Assets)if(!FVoxelEditorAssetIO::Save(A,Error))return false;
    return FVoxelEditorAssetIO::Save(&Set,Error);
}
