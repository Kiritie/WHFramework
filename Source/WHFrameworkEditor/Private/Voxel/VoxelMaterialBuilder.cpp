#include "Voxel/VoxelMaterialBuilder.h"
#include "Voxel/VoxelEditorAssetIO.h"
#include "Engine/Texture2DArray.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialExpressionTextureSampleParameter2DArray.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"
#include "Materials/MaterialExpressionVertexNormalWS.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionDepthFade.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionCameraPositionWS.h"
namespace
{
    // Store the fractional position within the owning cell, so even distant grid indices fit in one interpolator.
    // A positive normal owns the cell immediately below its integer plane; a negative normal owns the one above it.
    const TCHAR* VoxelFaceFractionCode = TEXT(
        "float3 axis=step(0.99999,abs(FaceNormal)); "
        "float plane=dot(P/25.0,axis); "
        "float delta=plane-round(plane); "
        "float tolerance=min(0.25,max(0.0009765625,abs(plane)*0.00000024)); "
        "return abs(delta)<=tolerance ? delta+step(0.0,dot(FaceNormal,axis)) : frac(plane);");
    const TCHAR* VoxelPaletteShadingCode = TEXT(
        "float3 cellPosition=P/25.0; "
        "float3 axis=step(0.99999,abs(FaceNormal)); "
        "float3 cell=lerp(floor(cellPosition),round(cellPosition-FaceFraction),axis); "
        "float variation=frac(sin(dot(cell,float3(17.13,43.71,11.97)))*43758.5453); "
        "float footprint=max(length(ddx(cellPosition)),length(ddy(cellPosition))); "
        "float detailWeight=1.0-smoothstep(0.2,1.0,footprint); "
        "float2 patch=abs(frac(float2(dot(P.xy,float2(0.00059,0.00034)),dot(P.xy,float2(-0.00027,0.00043))))*2.0-1.0); "
        "patch=patch*patch*(3.0-2.0*patch); "
        "float shade=lerp(0.78,1.0,patch.x*0.65+patch.y*0.35); "
        "float cellShade=1.0+(variation*2.0-1.0)*0.08*detailWeight; "
        "return saturate(Tex.rgb*Tint.rgb*shade*cellShade);");
    template<class T> T* Node(UMaterial* M,int32 X,int32 Y)
    {return CastChecked<T>(UMaterialEditingLibrary::CreateMaterialExpression(M,T::StaticClass(),X,Y));}
    void AddInput(UMaterialExpressionCustom* C,const TCHAR* Name,UMaterialExpression* E,int32 Output=0)
    {FCustomInput I;I.InputName=Name;I.Input.Connect(Output,E);C->Inputs.Add(I);}
    void ConnectPaletteFace(UMaterial* Material, UMaterialExpressionCustom* Palette, UMaterialExpression* Position)
    {
        auto* Normal = Node<UMaterialExpressionVertexNormalWS>(Material, -1300, -460);
        auto* Fraction = Node<UMaterialExpressionCustom>(Material, -1030, -440);
        Fraction->OutputType = CMOT_Float1;
        Fraction->Description = TEXT("Owning voxel face coordinate at the mesh vertex");
        Fraction->Code = VoxelFaceFractionCode;
        Fraction->Inputs.Reset();
        AddInput(Fraction, TEXT("P"), Position);
        AddInput(Fraction, TEXT("FaceNormal"), Normal);
        auto* Interpolator = Node<UMaterialExpressionVertexInterpolator>(Material, -650, -360);
        Interpolator->Input.Connect(0, Fraction);
        AddInput(Palette, TEXT("FaceNormal"), Normal);
        AddInput(Palette, TEXT("FaceFraction"), Interpolator);
    }
	UMaterialExpressionScalarParameter* Scalar(UMaterial* M, const TCHAR* Name, float Value, int32 Y)
	{
		auto* Parameter = Node<UMaterialExpressionScalarParameter>(M, -1400, Y);
		Parameter->ParameterName = Name;
		Parameter->DefaultValue = Value;
		return Parameter;
	}
	UMaterialExpressionVectorParameter* Vector(UMaterial* M, const TCHAR* Name, FLinearColor Value, int32 Y)
	{
		auto* Parameter = Node<UMaterialExpressionVectorParameter>(M, -1600, Y);
		Parameter->ParameterName = Name;
		Parameter->DefaultValue = Value;
		return Parameter;
	}
}
UMaterial* FVoxelMaterialBuilder::BuildMaster(const FString& Path,EVoxelRenderGroup Group,UTexture2DArray* Array,FString& Error)
{
    if(!Array){Error=TEXT("Material requires an array texture");return nullptr;}
    UMaterial* M=Cast<UMaterial>(FVoxelEditorAssetIO::LoadOrCreate(UMaterial::StaticClass(),Path,Error));
    if(!M)return nullptr;
    M->PreEditChange(nullptr);UMaterialEditingLibrary::DeleteAllMaterialExpressions(M);
    M->MaterialDomain=MD_Surface;M->SetShadingModel(MSM_DefaultLit);
    M->TwoSided=Group==EVoxelRenderGroup::Foliage||Group==EVoxelRenderGroup::Masked||Group==EVoxelRenderGroup::Water;
    const bool Trans=Group==EVoxelRenderGroup::Water||Group==EVoxelRenderGroup::Translucent;
    M->BlendMode=Trans?BLEND_Translucent:(M->TwoSided?BLEND_Masked:BLEND_Opaque);
    M->OpacityMaskClipValue=0.4f;
    auto* UV=Node<UMaterialExpressionTextureCoordinate>(M,-1000,0);UV->CoordinateIndex=0;
    auto* Layer=Node<UMaterialExpressionTextureCoordinate>(M,-1000,160);Layer->CoordinateIndex=1;
    auto* FPS=Node<UMaterialExpressionTextureCoordinate>(M,-1000,300);FPS->CoordinateIndex=2;
    auto* Time=Node<UMaterialExpressionTime>(M,-1000,440);
    auto* Pos=Node<UMaterialExpressionWorldPosition>(M,-1000,580);
    auto* Color=Node<UMaterialExpressionVertexColor>(M,-1000,720);
	auto* FlowSpeed = Scalar(M, TEXT("FlowSpeed"), 0.35f, 0);
	auto* WaveScale = Scalar(M, TEXT("WaveScale"), 1.f, 120);
	auto* FoamStrength = Scalar(M, TEXT("FoamStrength"), 0.15f, 240);
	auto* WindStrength = Scalar(M, TEXT("WindStrength"), 3.f, 360);
	auto* WindFrequency = Scalar(M, TEXT("WindFrequency"), 1.8f, 480);
    auto* Coord=Node<UMaterialExpressionCustom>(M,-650,0);Coord->OutputType=CMOT_Float3;
    Coord->Description=TEXT("Voxel array layer, animation and water UV");
    Coord->Code=Group==EVoxelRenderGroup::Water?
        TEXT("float2 p=UV+float2(T*Speed*0.1,T*Speed*0.054); return float3(p,L.x+fmod(floor(T*F.x),max(1.0,L.y)));"):
        TEXT("return float3(UV,L.x+fmod(floor(T*F.x),max(1.0,L.y)));");
    AddInput(Coord,TEXT("UV"),UV);AddInput(Coord,TEXT("L"),Layer);AddInput(Coord,TEXT("F"),FPS);AddInput(Coord,TEXT("T"),Time);
	AddInput(Coord, TEXT("Speed"), FlowSpeed);
    auto* Sample=Node<UMaterialExpressionTextureSampleParameter2DArray>(M,-350,0);
    Sample->ParameterName=TEXT("VoxelArray");Sample->Texture=Array;Sample->SamplerType=SAMPLERTYPE_Color;
    Sample->Coordinates.Connect(0,Coord);
    UMaterialExpression* BaseColor=Sample;
	if (Group == EVoxelRenderGroup::Water)
	{
		auto* Shallow = Vector(M, TEXT("BaseColor"), FLinearColor::FromSRGBColor(FColor::FromHex(TEXT("53C7DD"))), 0);
		auto* Deep = Vector(M, TEXT("DepthColor"), FLinearColor::FromSRGBColor(FColor::FromHex(TEXT("237FA5"))), 150);
		auto* Depth = Node<UMaterialExpressionDepthFade>(M, -650, 1250);
		Depth->FadeDistanceDefault = 700.f;
		auto* Contact = Node<UMaterialExpressionDepthFade>(M, -650, 1380);
		Contact->FadeDistanceDefault = 30.f;
		auto* WaterColor = Node<UMaterialExpressionCustom>(M, -100, 0);
		WaterColor->OutputType = CMOT_Float3;
		WaterColor->Code = TEXT("float foam=(1.0-Contact)*Foam*(0.65+0.35*sin(T*1.7+P.x*0.07+P.y*0.04)); return lerp(lerp(Shallow,Deep,saturate(D)),float3(0.85,0.96,0.97),foam);");
		AddInput(WaterColor, TEXT("Shallow"), Shallow);
		AddInput(WaterColor, TEXT("Deep"), Deep);
		AddInput(WaterColor, TEXT("D"), Depth);
		AddInput(WaterColor, TEXT("Contact"), Contact);
		AddInput(WaterColor, TEXT("Foam"), FoamStrength);
		AddInput(WaterColor, TEXT("P"), Pos);
		AddInput(WaterColor, TEXT("T"), Time);
		BaseColor = WaterColor;
		auto* Refraction = Scalar(M, TEXT("RefractionStrength"), 1.02f, 600);
		UMaterialEditingLibrary::ConnectMaterialProperty(Refraction, TEXT(""), MP_Refraction);
	}
    if(Group==EVoxelRenderGroup::Opaque)
    {
        auto* Stylized=Node<UMaterialExpressionCustom>(M,-100,0);
        Stylized->OutputType=CMOT_Float3;
        Stylized->Description=TEXT("World palette tint and restrained per-cell color variation");
		Stylized->Code = VoxelPaletteShadingCode;
        AddInput(Stylized,TEXT("Tex"),Sample);
        AddInput(Stylized,TEXT("Tint"),Color);
        AddInput(Stylized,TEXT("P"),Pos);
        ConnectPaletteFace(M, Stylized, Pos);
        BaseColor=Stylized;
    }
	if (Group == EVoxelRenderGroup::Foliage)
	{
		auto* Tinted = Node<UMaterialExpressionCustom>(M, -100, 0);
		Tinted->OutputType = CMOT_Float3;
		Tinted->Description = TEXT("Voxel foliage palette tint");
		Tinted->Code = TEXT("return Tex.rgb * Tint.rgb;");
		AddInput(Tinted, TEXT("Tex"), Sample);
		AddInput(Tinted, TEXT("Tint"), Color);
		BaseColor = Tinted;
	}
    bool OK=UMaterialEditingLibrary::ConnectMaterialProperty(BaseColor,TEXT(""),MP_BaseColor);
    auto* Rough=Node<UMaterialExpressionConstant>(M,-300,360);Rough->R=Trans?0.12f:0.9f;
    OK&=UMaterialEditingLibrary::ConnectMaterialProperty(Rough,TEXT(""),MP_Roughness);
    if(Group==EVoxelRenderGroup::Opaque)
    {
        auto* Specular=Node<UMaterialExpressionConstant>(M,-300,470);Specular->R=0.16f;
        OK&=UMaterialEditingLibrary::ConnectMaterialProperty(Specular,TEXT(""),MP_Specular);
    }
    if(M->BlendMode==BLEND_Masked)
    {
		if (Group == EVoxelRenderGroup::Foliage)
		{
			auto* Camera = Node<UMaterialExpressionCameraPositionWS>(M, -900, 1550);
			auto* FadeStart = Scalar(M, TEXT("FoliageFadeStart"), 0.f, 1560);
			auto* FadeEnd = Scalar(M, TEXT("FoliageFadeEnd"), 0.f, 1680);
			auto* FadeMask = Node<UMaterialExpressionCustom>(M, -300, 1550);
			FadeMask->OutputType = CMOT_Float1;
			FadeMask->Code = TEXT("return A * (End > Start ? saturate((End-distance(P,C))/max(1.0,End-Start)) : 1.0);");
			AddInput(FadeMask, TEXT("A"), Sample, 4);
			AddInput(FadeMask, TEXT("P"), Pos);
			AddInput(FadeMask, TEXT("C"), Camera);
			AddInput(FadeMask, TEXT("Start"), FadeStart);
			AddInput(FadeMask, TEXT("End"), FadeEnd);
			OK &= UMaterialEditingLibrary::ConnectMaterialProperty(FadeMask, TEXT(""), MP_OpacityMask);
		}
		else
		{
			OK &= UMaterialEditingLibrary::ConnectMaterialProperty(Sample, TEXT("A"), MP_OpacityMask);
		}
    }
    if(Group==EVoxelRenderGroup::Emissive)OK&=UMaterialEditingLibrary::ConnectMaterialProperty(Sample,TEXT("RGB"),MP_EmissiveColor);
    if(Trans)
    {
        auto* Fade=Node<UMaterialExpressionDepthFade>(M,-600,850);Fade->FadeDistanceDefault=80.f;Fade->OpacityDefault=1.f;
        auto* Fresnel=Node<UMaterialExpressionFresnel>(M,-600,1050);
        auto* Opacity=Node<UMaterialExpressionCustom>(M,-250,850);Opacity->OutputType=CMOT_Float1;
        Opacity->Code=Group==EVoxelRenderGroup::Water?TEXT("return saturate((0.35+0.45*F)*D);"):TEXT("return saturate(A*0.5);");
        AddInput(Opacity,TEXT("A"),Sample,4);AddInput(Opacity,TEXT("D"),Fade);AddInput(Opacity,TEXT("F"),Fresnel);
        OK&=UMaterialEditingLibrary::ConnectMaterialProperty(Opacity,TEXT(""),MP_Opacity);
    }
    if(Group==EVoxelRenderGroup::Foliage||Group==EVoxelRenderGroup::Water)
    {
        auto* Wind=Node<UMaterialExpressionCustom>(M,-250,600);Wind->OutputType=CMOT_Float3;
        Wind->Code=Group==EVoxelRenderGroup::Foliage?
            TEXT("float a=sin(T*Frequency+P.x*0.008+P.y*0.006)*Mask*Strength;return float3(a,a*0.3,0);"):
            TEXT("return float3(0,0,sin(T*1.5+P.x*0.012)*sin(T*0.8+P.y*0.011)*Wave);");
        AddInput(Wind,TEXT("P"),Pos);AddInput(Wind,TEXT("T"),Time);AddInput(Wind,TEXT("Mask"),Color,Group==EVoxelRenderGroup::Foliage?4:1);
		AddInput(Wind, TEXT("Strength"), WindStrength);
		AddInput(Wind, TEXT("Frequency"), WindFrequency);
		AddInput(Wind, TEXT("Wave"), WaveScale);
        OK&=UMaterialEditingLibrary::ConnectMaterialProperty(Wind,TEXT(""),MP_WorldPositionOffset);
    }
    if(!OK){Error=TEXT("Material graph connection failed: ")+Path;return nullptr;}
    M->PostEditChange();UMaterialEditingLibrary::RecompileMaterial(M);
    return FVoxelEditorAssetIO::Save(M,Error)?M:nullptr;
}
UMaterialInstanceConstant* FVoxelMaterialBuilder::BuildInstance(const FString& Path,UMaterial* Parent,UTexture2DArray* Array,FString& Error)
{
    if(!Parent||!Array){Error=TEXT("Missing material parent or texture array");return nullptr;}
    auto* MI=Cast<UMaterialInstanceConstant>(FVoxelEditorAssetIO::LoadOrCreate(UMaterialInstanceConstant::StaticClass(),Path,Error));
    if(!MI)return nullptr;
    UMaterialEditingLibrary::SetMaterialInstanceParent(MI,Parent);
    MI->SetTextureParameterValueEditorOnly(FMaterialParameterInfo(TEXT("VoxelArray")),Array);
    UMaterialEditingLibrary::UpdateMaterialInstance(MI);
    return FVoxelEditorAssetIO::Save(MI,Error)?MI:nullptr;
}

bool FVoxelMaterialBuilder::UpdatePaletteShading(UMaterial* InMaterial, const bool bWrite, FString& OutError)
{
    if (!InMaterial)
    {
        OutError = TEXT("Palette shading requires an existing material");
        return false;
    }
    const FExpressionInput* BaseColorInput = InMaterial->GetExpressionInputForProperty(MP_BaseColor);
    auto* Palette = BaseColorInput ? Cast<UMaterialExpressionCustom>(BaseColorInput->Expression) : nullptr;
    if (!Palette || Palette->Description != TEXT("World palette tint and restrained per-cell color variation"))
    {
        OutError = TEXT("Palette shading expression is not connected to BaseColor: ") + InMaterial->GetPathName();
        return false;
    }
    for (const FName InputName : {FName(TEXT("Tex")), FName(TEXT("Tint")), FName(TEXT("P"))})
    {
        if (!Palette->Inputs.ContainsByPredicate([InputName](const FCustomInput& Input)
            { return Input.InputName == InputName && Input.Input.Expression; }))
        {
            OutError = TEXT("Palette shading input is disconnected: ") + InputName.ToString();
            return false;
        }
    }
    const auto FindInput = [Palette](FName Name)
    {
        return Palette->Inputs.FindByPredicate([Name](const FCustomInput& Input) { return Input.InputName == Name; });
    };
    const auto* FaceNormal = FindInput(TEXT("FaceNormal"));
    const auto* FaceFraction = FindInput(TEXT("FaceFraction"));
    const auto* Interpolator = FaceFraction ? Cast<UMaterialExpressionVertexInterpolator>(FaceFraction->Input.Expression) : nullptr;
    auto* Fraction = Interpolator ? Cast<UMaterialExpressionCustom>(Interpolator->Input.Expression) : nullptr;
    if ((FaceNormal || FaceFraction) && (!FaceNormal || !Cast<UMaterialExpressionVertexNormalWS>(FaceNormal->Input.Expression) || !Fraction))
    {
        OutError = TEXT("Opaque palette face coordinate has an incomplete vertex input: ") + InMaterial->GetPathName();
        return false;
    }
    if (Palette->Code == VoxelPaletteShadingCode && Fraction && Fraction->Code == VoxelFaceFractionCode) return true;
    if (!bWrite)
    {
        OutError = TEXT("Palette shading asset has not been updated: ") + InMaterial->GetPathName();
        return false;
    }
    InMaterial->Modify();
    Palette->Modify();
    InMaterial->PreEditChange(nullptr);
    if (Fraction)
    {
        Fraction->Modify();
        Fraction->Code = VoxelFaceFractionCode;
    }
    else
    {
        ConnectPaletteFace(InMaterial, Palette, FindInput(TEXT("P"))->Input.Expression);
    }
    Palette->Code = VoxelPaletteShadingCode;
    InMaterial->PostEditChange();
    UMaterialEditingLibrary::RecompileMaterial(InMaterial);
    return FVoxelEditorAssetIO::Save(InMaterial, OutError);
}
