#include "Common/Asset/AssetMeshSourceMaterials.h"

#include "Common/Asset/AssetSourceTextureEditor.h"
#include "Common/Asset/AssetMeshSourceData.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "UObject/Package.h"

namespace
{
	template <typename T>
	T* NewCharacterSurfaceAsset(const FString& Directory)
	{
		if (Directory.IsEmpty())
		{
			return NewObject<T>(GetTransientPackage(), NAME_None, RF_Transient);
		}
		const FString Name = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		return NewObject<T>(CreatePackage(*(Directory / Name)), FName(*Name), RF_Public | RF_Standalone);
	}

	UTexture* ReadCharacterTextureParameter(UMaterialInterface& Material, FName Parameter, FName Switch)
	{
		const FMaterialParameterInfo ParameterInfo(Parameter);
		UTexture* Texture = nullptr;
		if (Material.GetTextureParameterValue(ParameterInfo, Texture, true))
		{
			return Texture;
		}
		bool bConnected = false;
		FGuid Expression;
		if (Material.GetStaticSwitchParameterValue(FMaterialParameterInfo(Switch), bConnected, Expression) && bConnected)
		{
			Material.GetTextureParameterValue(ParameterInfo, Texture);
		}
		return Texture;
	}

	UTexture* ReadCharacterTextureInput(UMaterial& Material, EMaterialProperty Property, int32& UV)
	{
		const FExpressionInput* Input = Material.GetExpressionInputForProperty(Property);
		if (const UMaterialExpressionTextureSample* Sample = Input ? Cast<UMaterialExpressionTextureSample>(Input->Expression) : nullptr)
		{
			UV = Sample->ConstCoordinate;
			if (const UMaterialExpressionTextureCoordinate* Coordinate = Cast<UMaterialExpressionTextureCoordinate>(Sample->Coordinates.Expression))
			{
				UV = Coordinate->CoordinateIndex;
			}
			return Sample->Texture;
		}
		return nullptr;
	}
}

int32 AssetMeshSourceMaterials::ReadTexture(UTexture* Texture, FCharacterSourceData& Data, FString& Error)
{
	if (!Texture)
	{
		return INDEX_NONE;
	}
	const FName Name = Texture->GetFName();
	UTexture2D* Texture2D = Cast<UTexture2D>(Texture);
	TArray64<uint8> Pixels;
	if (!Texture2D || !Texture2D->Source.IsValid() || Texture2D->Source.GetNumBlocks() != 1 ||
		!Texture2D->Source.GetMipData(Pixels, 0) || Pixels.Num() > MAX_int32)
	{
		Error = TEXT("Could not read source pixels for texture: ") + Texture->GetName();
		return INDEX_NONE;
	}
	const int32 Width = Texture2D->Source.GetSizeX();
	const int32 Height = Texture2D->Source.GetSizeY();
	const ETextureSourceFormat Format = Texture2D->Source.GetFormat();
	const int32 Existing = Data.Textures.IndexOfByPredicate([&](const FCharacterSourceTexture& SourceTexture)
	{
		return SourceTexture.Name == Name && SourceTexture.Width == Width && SourceTexture.Height == Height &&
			SourceTexture.Format == Format && SourceTexture.bSRGB == Texture2D->SRGB &&
			SourceTexture.Compression == Texture2D->CompressionSettings && SourceTexture.Pixels.Num() == Pixels.Num() &&
			FMemory::Memcmp(SourceTexture.Pixels.GetData(), Pixels.GetData(), Pixels.Num()) == 0;
	});
	if (Existing != INDEX_NONE)
	{
		return Existing;
	}
	FCharacterSourceTexture& SourceTexture = Data.Textures.AddDefaulted_GetRef();
	SourceTexture.Name = Name;
	SourceTexture.Width = Width;
	SourceTexture.Height = Height;
	SourceTexture.Format = Format;
	SourceTexture.bSRGB = Texture2D->SRGB;
	SourceTexture.Compression = Texture2D->CompressionSettings;
	SourceTexture.Pixels.Append(Pixels.GetData(), static_cast<int32>(Pixels.Num()));
	return Data.Textures.Num() - 1;
}

bool AssetMeshSourceMaterials::Read(FName Slot, UMaterialInterface* Material, const FString& ImportDirectory, FCharacterSourceData& Data, FString& Error)
{
	FCharacterSourceMaterial& Surface = Data.Materials.AddDefaulted_GetRef();
	Surface.Name = Slot.IsNone() ? FName(*FString::Printf(TEXT("Material_%d"), Data.Materials.Num() - 1)) : Slot;
	if (!Material)
	{
		return true;
	}
	if (!Material->GetOutermost()->GetName().StartsWith(ImportDirectory + TEXT("/")))
	{
		if (!Material->HasAnyFlags(RF_Transient) && Material->GetOutermost() != GetTransientPackage())
		{
			Surface.SharedMaterial = Material;
		}
		return true;
	}
	Surface.bTwoSided = Material->IsTwoSided();
	const auto ReadParameter = [&Data, &Error, Material](FName Texture, FName Switch)
	{
		return ReadTexture(ReadCharacterTextureParameter(*Material, Texture, Switch), Data, Error);
	};
	Surface.BaseColorTexture = ReadParameter(TEXT("BaseColorTexture"), TEXT("bHasBaseColorTexture"));
	Surface.NormalTexture = ReadParameter(TEXT("NormalTexture"), TEXT("bHasNormalTexture"));
	Surface.MetallicRoughnessTexture = ReadParameter(TEXT("MetallicRoughnessTexture"), TEXT("bHasMetallicRoughnessTexture"));
	Material->GetVectorParameterValue(FMaterialParameterInfo(TEXT("BaseColorFactor")), Surface.BaseColor);
	Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("RoughnessFactor")), Surface.Roughness);
	Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("MetallicFactor")), Surface.Metallic);
	float UV = 0.f;
	if (Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("BaseColorTexture_TexCoord")), UV)) Surface.BaseColorUV = FMath::RoundToInt(UV);
	if (Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("NormalTexture_TexCoord")), UV)) Surface.NormalUV = FMath::RoundToInt(UV);
	if (Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("MetallicRoughnessTexture_TexCoord")), UV)) Surface.MetallicRoughnessUV = FMath::RoundToInt(UV);
	const auto ReadTextureOverride = [&Data, &Error, Material](FName Name)
	{
		UTexture* Texture = nullptr;
		return Material->GetTextureParameterValue(FMaterialParameterInfo(Name), Texture, true)
			? ReadTexture(Texture, Data, Error) : INDEX_NONE;
	};
	if (Surface.BaseColorTexture == INDEX_NONE)
	{
		for (FName Parameter : {FName(TEXT("BaseColor")), FName(TEXT("DiffuseColor")), FName(TEXT("UnlitColor"))})
		{
			const FName TextureParameter(*(Parameter.ToString() + TEXT("Map")));
			Surface.BaseColorTexture = ReadTextureOverride(TextureParameter);
			if (Surface.BaseColorTexture != INDEX_NONE)
			{
				Surface.BaseColor = FLinearColor::White;
				break;
			}
			if (Material->GetVectorParameterValue(FMaterialParameterInfo(Parameter), Surface.BaseColor, true))
			{
				break;
			}
		}
	}
	if (Surface.NormalTexture == INDEX_NONE)
	{
		bool bBumpMap = false;
		FGuid Expression;
		Material->GetStaticSwitchParameterValue(FMaterialParameterInfo(TEXT("bHasBump")), bBumpMap, Expression);
		if (!bBumpMap)
		{
			Surface.NormalTexture = ReadTextureOverride(TEXT("NormalMap"));
		}
	}
	if (Surface.MetallicRoughnessTexture == INDEX_NONE)
	{
		Surface.RoughnessTexture = ReadTextureOverride(TEXT("RoughnessMap"));
		Surface.MetallicTexture = ReadTextureOverride(TEXT("MetallicMap"));
		if (Surface.RoughnessTexture != INDEX_NONE)
		{
			Surface.Roughness = 1.f;
		}
		else
		{
			Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("Roughness")), Surface.Roughness, true);
		}
		if (Surface.MetallicTexture != INDEX_NONE)
		{
			Surface.Metallic = 1.f;
		}
		else
		{
			Material->GetScalarParameterValue(FMaterialParameterInfo(TEXT("Metallic")), Surface.Metallic, true);
		}
	}
	if (UMaterial* Graph = Cast<UMaterial>(Material))
	{
		int32 UnusedUV = 0;
		Surface.BaseColorTexture = ReadTexture(ReadCharacterTextureInput(*Graph, MP_BaseColor, Surface.BaseColorUV), Data, Error);
		Surface.NormalTexture = ReadTexture(ReadCharacterTextureInput(*Graph, MP_Normal, Surface.NormalUV), Data, Error);
		Surface.RoughnessTexture = ReadTexture(ReadCharacterTextureInput(*Graph, MP_Roughness, UnusedUV), Data, Error);
		Surface.MetallicTexture = ReadTexture(ReadCharacterTextureInput(*Graph, MP_Metallic, UnusedUV), Data, Error);
		Surface.Roughness = Surface.RoughnessTexture == INDEX_NONE ? Surface.Roughness : 1.f;
		Surface.Metallic = Surface.MetallicTexture == INDEX_NONE ? Surface.Metallic : 1.f;
		const FExpressionInput* Input = Graph->GetExpressionInputForProperty(MP_BaseColor);
		if (const UMaterialExpressionConstant3Vector* Constant = Input ? Cast<UMaterialExpressionConstant3Vector>(Input->Expression) : nullptr)
		{
			Surface.BaseColor = Constant->Constant;
		}
	}
	return Error.IsEmpty();
}

void AssetMeshSourceMaterials::ResolveTextureRoles(const FString& ModelFile, FCharacterSourceData& Data, TArray<FString>& Warnings)
{
	// Match whole texture-set stems, never pixel colour or directory order.
	const auto TextureSet = [](FString Name)
	{
		Name.ToLowerInline();
		Name.ReplaceInline(TEXT("-"), TEXT("_"));
		Name.ReplaceInline(TEXT("."), TEXT("_"));
		return Name;
	};
	const auto Stem = [](FString Name)
	{
		for (const TCHAR* Suffix : {TEXT("_base_color"), TEXT("_basecolor"), TEXT("_albedo"), TEXT("_diffuse"),
			TEXT("_color"), TEXT("_normal"), TEXT("_norm"), TEXT("_nrm"), TEXT("_n"), TEXT("_d")})
		{
			if (Name.RemoveFromEnd(Suffix)) break;
		}
		return Name;
	};
	TMap<FString, TArray<FString>> Files;
	const FString Directory = FPaths::GetPath(ModelFile);
	for (const FString& Folder : {Directory / TEXT("Textures"), Directory})
	{
		TArray<FString> Names;
		IFileManager::Get().FindFiles(Names, *(Folder / TEXT("*")), true, false);
		for (const FString& Name : Names)
		{
			const FString Ext = FPaths::GetExtension(Name).ToLower();
			if (Ext == TEXT("png") || Ext == TEXT("jpg") || Ext == TEXT("jpeg"))
				Files.FindOrAdd(TextureSet(FPaths::GetBaseFilename(Name))).Add(Folder / Name);
		}
	}
	TMap<FString, TArray<int32>> Imported;
	for (int32 Index = 0; Index < Data.Textures.Num(); ++Index)
		Imported.FindOrAdd(TextureSet(Data.Textures[Index].Name.ToString())).Add(Index);

	for (FCharacterSourceMaterial& Surface : Data.Materials)
	{
		if (!Surface.SharedMaterial.IsNull()) continue;
		TArray<FString> Sets;
		for (int32 Index : {Surface.BaseColorTexture, Surface.NormalTexture})
		{
			if (Data.Textures.IsValidIndex(Index)) Sets.AddUnique(Stem(TextureSet(Data.Textures[Index].Name.ToString())));
		}
		Sets.AddUnique(TextureSet(Surface.Name.ToString()));
		if (Data.Materials.Num() == 1) Sets.AddUnique(TextureSet(FPaths::GetBaseFilename(ModelFile)));
		const auto FindImage = [&](std::initializer_list<const TCHAR*> Suffixes) -> int32
		{
			for (const FString& Set : Sets)
			{
				FString Match;
				for (const TCHAR* Suffix : Suffixes)
				{
					const FString Key = Set + Suffix;
					const auto* Existing = Imported.Find(Key);
					const auto* Paths = Files.Find(Key);
					if (!Existing && !Paths) continue;
					if (!Match.IsEmpty() || (Existing ? Existing->Num() : Paths->Num()) != 1)
					{
						Warnings.Add(FString::Printf(TEXT("%s: ambiguous texture set '%s' for slot %s (%s). Select the image manually."), *ModelFile, *Set, *Surface.Name.ToString(), *Suffixes.begin()));
						return INDEX_NONE;
					}
					Match = Key;
				}
				if (Match.IsEmpty()) continue;
				if (const auto* Existing = Imported.Find(Match)) return (*Existing)[0];
				const FString& File = Files.FindChecked(Match)[0];
				FCharacterSourceTexture Image;
				FString Error;
				if (!AssetSourceTextureEditor::ReadImageFile(File, Image, Error))
				{
					Warnings.Add(ModelFile + TEXT(" | ") + Surface.Name.ToString() + TEXT(" | ") + File + TEXT(": ") + Error);
					return INDEX_NONE;
				}
				const int32 Index = Data.Textures.Add(MoveTemp(Image));
				Imported.FindOrAdd(Match).Add(Index);
				return Index;
			}
			return INDEX_NONE;
		};
		if (Surface.BaseColorTexture == INDEX_NONE)
			Surface.BaseColorTexture = FindImage({TEXT("_basecolor"), TEXT("_base_color"), TEXT("_albedo"), TEXT("_diffuse"), TEXT("_color")});
		if (Surface.NormalTexture == INDEX_NONE)
		{
			Surface.NormalTexture = FindImage({TEXT("_normal"), TEXT("_nrm"), TEXT("_norm"), TEXT("_n")});
			if (Surface.NormalTexture != INDEX_NONE) Surface.NormalUV = Surface.BaseColorUV;
		}
		if (Surface.MetallicRoughnessTexture == INDEX_NONE && Surface.RoughnessTexture == INDEX_NONE && Surface.MetallicTexture == INDEX_NONE)
		{
			Surface.MetallicRoughnessTexture = FindImage({TEXT("_rm"), TEXT("_orm"), TEXT("_metallicroughness"),
				TEXT("_metallic_roughness"), TEXT("_occlusionroughnessmetallic")});
			if (Surface.MetallicRoughnessTexture != INDEX_NONE)
			{
				Surface.MetallicRoughnessUV = Surface.BaseColorTexture != INDEX_NONE ? Surface.BaseColorUV : Surface.NormalUV;
				Surface.Roughness = Surface.Metallic = 1.f;
			}
		}
		if (Surface.MetallicRoughnessTexture == INDEX_NONE)
		{
			if (Surface.RoughnessTexture == INDEX_NONE)
			{
				Surface.RoughnessTexture = FindImage({TEXT("_roughness"), TEXT("_rough")});
				if (Surface.RoughnessTexture != INDEX_NONE) Surface.Roughness = 1.f;
			}
			if (Surface.MetallicTexture == INDEX_NONE)
			{
				Surface.MetallicTexture = FindImage({TEXT("_metallic"), TEXT("_metalness")});
				if (Surface.MetallicTexture != INDEX_NONE) Surface.Metallic = 1.f;
			}
		}
	}
	for (const auto& Pair : Files)
	{
		const FString& Key = Pair.Key;
		if (Imported.Contains(Key)) continue;
		const bool bScalar = Key.EndsWith(TEXT("_metallic")) || Key.EndsWith(TEXT("_metalness")) ||
			Key.EndsWith(TEXT("_roughness")) || Key.EndsWith(TEXT("_rough"));
		const bool bPacked = Key.EndsWith(TEXT("_rm")) || Key.EndsWith(TEXT("_orm")) ||
			Key.EndsWith(TEXT("_metallicroughness")) || Key.EndsWith(TEXT("_metallic_roughness")) ||
			Key.EndsWith(TEXT("_occlusionroughnessmetallic"));
		if (!bScalar && !bPacked && !Key.EndsWith(TEXT("_normal")) && !Key.EndsWith(TEXT("_basecolor"))) continue;
		TArray<FString> Slots;
		for (const auto& Slot : Data.Materials)
			if (Slot.SharedMaterial.IsNull()) Slots.Add(Slot.Name.ToString());
		if (!Slots.IsEmpty()) Warnings.Add(FString::Printf(TEXT("%s | slot(s) %s: unmatched image %s. Check set name or existing connections."),
			*ModelFile, *FString::Join(Slots, TEXT(", ")), *Pair.Value[0]));
	}

	// A single imported image can feed both colour and data inputs. Keep colour pixels and settings intact.
	TSet<int32> Colour;
	for (const auto& Surface : Data.Materials) Colour.Add(Surface.BaseColorTexture);
	TMap<int32, int32> Normals;
	TMap<int32, int32> Masks;
	const auto Configure = [&](int32& Index, TextureCompressionSettings Compression, TMap<int32, int32>& Remap)
	{
		if (!Data.Textures.IsValidIndex(Index)) return;
		if (const int32* Existing = Remap.Find(Index))
		{
			Index = *Existing;
			return;
		}
		const int32 Original = Index;
		if (Colour.Contains(Index) || (Compression == TC_Masks && Normals.Contains(Index)))
		{
			FCharacterSourceTexture Copy = Data.Textures[Index];
			const FString Base = Copy.Name.ToString() + (Compression == TC_Masks ? TEXT("_Masks") : TEXT("_Normal"));
			Copy.Name = FName(*Base);
			for (int32 Number = 2; Data.Textures.ContainsByPredicate([&Copy](const auto& Entry) { return Copy.Name == Entry.Name; }); ++Number)
				Copy.Name = FName(*FString::Printf(TEXT("%s_%d"), *Base, Number));
			Index = Data.Textures.Add(MoveTemp(Copy));
		}
		Remap.Add(Original, Index);
		Data.Textures[Index].bSRGB = false;
		Data.Textures[Index].Compression = Compression;
	};
	for (auto& Surface : Data.Materials) Configure(Surface.NormalTexture, TC_Normalmap, Normals);
	for (auto& Surface : Data.Materials)
	{
		Configure(Surface.MetallicRoughnessTexture, TC_Masks, Masks);
		Configure(Surface.RoughnessTexture, TC_Masks, Masks);
		Configure(Surface.MetallicTexture, TC_Masks, Masks);
	}
	for (int32 Index : Colour)
	{
		if (!Data.Textures.IsValidIndex(Index)) continue;
		Data.Textures[Index].bSRGB = true;
		Data.Textures[Index].Compression = TC_Default;
	}
}

bool AssetMeshSourceMaterials::Write(const FCharacterSourceData& Data, const TMap<FName, TSoftObjectPtr<UMaterialInterface>>& Overrides,
	const FString& Directory, TArray<UMaterialInterface*>& Materials,
	TArray<UObject*>& Created, FString& Error, TMap<const UObject*, FName>* SourceNames, const TSet<int32>* PreviewSlots)
{
	TSet<int32> PreviewTextures;
	if (PreviewSlots)
	{
		for (int32 Index : *PreviewSlots)
		{
			if (Data.Materials.IsValidIndex(Index))
			{
				const FCharacterSourceMaterial& Surface = Data.Materials[Index];
				for (int32 TextureIndex : {Surface.BaseColorTexture, Surface.NormalTexture, Surface.MetallicRoughnessTexture,
					Surface.RoughnessTexture, Surface.MetallicTexture})
				{
					PreviewTextures.Add(TextureIndex);
				}
			}
		}
	}
	TArray<UTexture2D*> Textures;
	Textures.SetNumZeroed(Data.Textures.Num());
	if (PreviewSlots) Materials.SetNumZeroed(Data.Materials.Num());
	for (int32 TextureIndex = 0; TextureIndex < Data.Textures.Num(); ++TextureIndex)
	{
		if (PreviewSlots && !PreviewTextures.Contains(TextureIndex)) continue;
		const FCharacterSourceTexture& Source = Data.Textures[TextureIndex];
		UTexture2D* Texture = NewCharacterSurfaceAsset<UTexture2D>(Directory);
		Created.Add(Texture);
		if (SourceNames)
		{
			SourceNames->Add(Texture, Source.Name);
		}
		if (!AssetSourceTextureEditor::Initialize(Source, *Texture, Error))
		{
			return false;
		}
		Textures[TextureIndex] = Texture;
	}
	for (int32 Index = 0; Index < Data.Materials.Num(); ++Index)
	{
		if (PreviewSlots && !PreviewSlots->Contains(Index)) continue;
		const FCharacterSourceMaterial& Surface = Data.Materials[Index];
		const auto AddMaterial = [&Materials, PreviewSlots, Index](UMaterialInterface* Material)
		{
			if (PreviewSlots) Materials[Index] = Material;
			else Materials.Add(Material);
		};
		if (const TSoftObjectPtr<UMaterialInterface>* Override = Overrides.Find(Surface.Name))
		{
			UMaterialInterface* Parent = Override->LoadSynchronous();
			if (!Parent)
			{
				Error = TEXT("Could not load material for slot: ") + Surface.Name.ToString();
				return false;
			}
			UTexture* DefaultTexture = nullptr;
			if (Parent->GetTextureParameterValue(FMaterialParameterInfo(TEXT("CharacterSourceBaseColor")), DefaultTexture))
			{
				UMaterialInstanceConstant* Instance = NewCharacterSurfaceAsset<UMaterialInstanceConstant>(Directory);
				Created.Add(Instance);
				if (SourceNames) SourceNames->Add(Instance, Surface.Name);
				UMaterialEditingLibrary::SetMaterialInstanceParent(Instance, Parent);
				if (Textures.IsValidIndex(Surface.BaseColorTexture))
				{
					Instance->SetTextureParameterValueEditorOnly(FMaterialParameterInfo(TEXT("CharacterSourceBaseColor")), Textures[Surface.BaseColorTexture]);
				}
				Instance->SetVectorParameterValueEditorOnly(FMaterialParameterInfo(TEXT("CharacterSourceBaseColorFactor")), Surface.BaseColor);
				Instance->PostEditChange();
				AddMaterial(Instance);
			}
			else
			{
				AddMaterial(Parent);
			}
			continue;
		}
		if (!Surface.SharedMaterial.IsNull())
		{
			UMaterialInterface* Shared = Surface.SharedMaterial.LoadSynchronous();
			if (!Shared)
			{
				Error = TEXT("Could not load material for slot: ") + Surface.Name.ToString();
				return false;
			}
			AddMaterial(Shared);
			continue;
		}
		UMaterial* Material = NewCharacterSurfaceAsset<UMaterial>(Directory);
		Created.Add(Material);
		if (SourceNames)
		{
			SourceNames->Add(Material, Surface.Name);
		}
		Material->TwoSided = Surface.bTwoSided;
		Material->SetUsageByFlag(MATUSAGE_SkeletalMesh, !Data.Bones.IsEmpty());
		const auto AddExpression = [Material](UClass* Type)
		{
			return UMaterialEditingLibrary::CreateMaterialExpression(Material, Type, 0, 0);
		};
		const auto SampleTexture = [&Textures, &AddExpression](int32 Index, int32 UV)
		{
			if (!Textures.IsValidIndex(Index))
			{
				return static_cast<UMaterialExpressionTextureSample*>(nullptr);
			}
			auto* Sample = CastChecked<UMaterialExpressionTextureSample>(AddExpression(UMaterialExpressionTextureSample::StaticClass()));
			Sample->Texture = Textures[Index];
			Sample->AutoSetSampleType();
			Sample->ConstCoordinate = UV;
			return Sample;
		};
		const auto ConnectFactor = [&AddExpression, Material](EMaterialProperty Property, UMaterialExpression* Factor,
			UMaterialExpressionTextureSample* Sample, int32 Channel)
		{
			FExpressionInput* Input = Material->GetExpressionInputForProperty(Property);
			if (Sample)
			{
				auto* Multiply = CastChecked<UMaterialExpressionMultiply>(AddExpression(UMaterialExpressionMultiply::StaticClass()));
				Multiply->A.Connect(0, Factor);
				Multiply->B.Connect(Channel, Sample);
				Input->Connect(0, Multiply);
			}
			else
			{
				Input->Connect(0, Factor);
			}
		};
		auto* BaseColor = CastChecked<UMaterialExpressionConstant3Vector>(AddExpression(UMaterialExpressionConstant3Vector::StaticClass()));
		BaseColor->Constant = Surface.BaseColor;
		ConnectFactor(MP_BaseColor, BaseColor, SampleTexture(Surface.BaseColorTexture, Surface.BaseColorUV), 0);
		if (auto* Normal = SampleTexture(Surface.NormalTexture, Surface.NormalUV))
		{
			Material->GetExpressionInputForProperty(MP_Normal)->Connect(0, Normal);
		}
		auto* Packed = SampleTexture(Surface.MetallicRoughnessTexture, Surface.MetallicRoughnessUV);
		auto* Roughness = CastChecked<UMaterialExpressionConstant>(AddExpression(UMaterialExpressionConstant::StaticClass()));
		Roughness->R = Surface.Roughness;
		ConnectFactor(MP_Roughness, Roughness, Packed ? Packed : SampleTexture(Surface.RoughnessTexture, 0), Packed ? 2 : 1);
		auto* Metallic = CastChecked<UMaterialExpressionConstant>(AddExpression(UMaterialExpressionConstant::StaticClass()));
		Metallic->R = Surface.Metallic;
		ConnectFactor(MP_Metallic, Metallic, Packed ? Packed : SampleTexture(Surface.MetallicTexture, 0), Packed ? 3 : 1);
		Material->PostEditChange();
		AddMaterial(Material);
	}
	return true;
}
