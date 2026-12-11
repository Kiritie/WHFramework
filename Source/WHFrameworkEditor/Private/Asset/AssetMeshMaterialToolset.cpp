#include "Asset/AssetSourceEditorToolset.h"

#include "Character/Asset/CharacterAsset.h"
#include "Character/CharacterEditor.h"
#include "Common/Asset/AssetMeshMaterialEdits.h"
#include "Common/Asset/AssetMeshMaterialImport.h"
#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/ObjectEditor.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	using AssetMeshMaterialEdits::FField;

	struct FChannel
	{
		const TCHAR* Name;
		FField Field;
	};

	const FChannel Channels[] = {
		{TEXT("BaseColor"), &FCharacterSourceMaterial::BaseColorTexture},
		{TEXT("Normal"), &FCharacterSourceMaterial::NormalTexture},
		{TEXT("Roughness"), &FCharacterSourceMaterial::RoughnessTexture},
		{TEXT("Metallic"), &FCharacterSourceMaterial::MetallicTexture},
		{TEXT("MetallicRoughness"), &FCharacterSourceMaterial::MetallicRoughnessTexture},
	};

	UObject* LoadMeshSource(const FString& SourcePath)
	{
		const FString ObjectPath = FPackageName::IsValidLongPackageName(SourcePath)
			? SourcePath + TEXT(".") + FPackageName::GetLongPackageAssetName(SourcePath) : SourcePath;
		if (!FPackageName::IsValidObjectPath(ObjectPath)) return nullptr;
		UObject* Asset = FSoftObjectPath(ObjectPath).TryLoad();
		return Asset && FSoftObjectPath(Asset).ToString() == ObjectPath ? Asset : nullptr;
	}

	FString ToJson(const TSharedRef<FJsonObject>& Object)
	{
		FString Output;
		FJsonSerializer::Serialize(Object, TJsonWriterFactory<>::Create(&Output));
		return Output;
	}

	TSharedRef<FJsonObject> ImageSummary(const FCharacterSourceTexture& Texture)
	{
		const TSharedRef<FJsonObject> Image = MakeShared<FJsonObject>();
		Image->SetStringField(TEXT("id"), Texture.Id.ToString(EGuidFormats::Digits));
		Image->SetStringField(TEXT("name"), Texture.Name.ToString());
		return Image;
	}

	template <typename AssetType>
	TSharedRef<FJsonObject> MaterialSummary(const AssetType& Source, const FCharacterSourceMaterial& Material)
	{
		const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("id"), Material.Id.ToString(EGuidFormats::Digits));
		Row->SetStringField(TEXT("name"), Material.Name.ToString());
		Row->SetStringField(TEXT("sharedMaterial"), Material.SharedMaterial.ToSoftObjectPath().ToString());
		if (const auto* Override = Source.MaterialOverrides.Find(Material.Name))
		{
			Row->SetStringField(TEXT("materialOverride"), Override->ToSoftObjectPath().ToString());
		}
		Row->SetBoolField(TEXT("canEditImages"), AssetMeshMaterialEdits::CanEditMaterial(Source, Material) &&
			AssetMeshMaterialEdits::FindUnique(Source.Data.Materials, Material.Id) != INDEX_NONE);
		const TSharedRef<FJsonObject> Bindings = MakeShared<FJsonObject>();
		for (const FChannel& Channel : Channels)
		{
			const int32 Index = Material.*Channel.Field;
			if (Index == INDEX_NONE)
			{
				Bindings->SetField(Channel.Name, MakeShared<FJsonValueNull>());
			}
			else if (Source.Data.Textures.IsValidIndex(Index))
			{
				Bindings->SetObjectField(Channel.Name, ImageSummary(Source.Data.Textures[Index]));
			}
			else
			{
				const TSharedRef<FJsonObject> Invalid = MakeShared<FJsonObject>();
				Invalid->SetNumberField(TEXT("invalidIndex"), Index);
				Bindings->SetObjectField(Channel.Name, Invalid);
			}
		}
		Row->SetObjectField(TEXT("images"), Bindings);
		return Row;
	}

	template <typename AssetType>
	FString Inspect(const AssetType& Source, const TCHAR* Type)
	{
		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("source"), Source.GetPathName());
		Result->SetStringField(TEXT("type"), Type);
		Result->SetBoolField(TEXT("dirty"), Source.GetOutermost()->IsDirty());
		TArray<TSharedPtr<FJsonValue>> Materials;
		Materials.Reserve(Source.Data.Materials.Num());
		for (const FCharacterSourceMaterial& Material : Source.Data.Materials)
		{
			Materials.Add(MakeShared<FJsonValueObject>(MaterialSummary(Source, Material)));
		}
		Result->SetArrayField(TEXT("materials"), MoveTemp(Materials));
		TArray<TSharedPtr<FJsonValue>> Images;
		Images.Reserve(Source.Data.Textures.Num());
		for (const FCharacterSourceTexture& Texture : Source.Data.Textures)
		{
			const TSharedRef<FJsonObject> Image = ImageSummary(Texture);
			Image->SetNumberField(TEXT("width"), Texture.Width);
			Image->SetNumberField(TEXT("height"), Texture.Height);
			Image->SetBoolField(TEXT("srgb"), Texture.bSRGB);
			Image->SetStringField(TEXT("compression"), StaticEnum<TextureCompressionSettings>()->GetNameStringByValue(Texture.Compression.GetValue()));
			Images.Add(MakeShared<FJsonValueObject>(Image));
		}
		Result->SetArrayField(TEXT("availableImages"), MoveTemp(Images));
		TArray<TSharedPtr<FJsonValue>> Parts;
		Parts.Reserve(Source.Data.Parts.Num());
		for (const FCharacterSourceMeshPart& Part : Source.Data.Parts)
		{
			const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("id"), Part.Id.ToString(EGuidFormats::Digits));
			Item->SetStringField(TEXT("name"), Part.Name.ToString());
			Item->SetStringField(TEXT("parentId"), Source.Data.Parts.IsValidIndex(Part.Parent)
				? Source.Data.Parts[Part.Parent].Id.ToString(EGuidFormats::Digits) : FString());
			Item->SetStringField(TEXT("materialId"), Source.Data.Materials.IsValidIndex(Part.Material)
				? Source.Data.Materials[Part.Material].Id.ToString(EGuidFormats::Digits) : FString());
			Item->SetBoolField(TEXT("locked"), Part.bLocked);
			Parts.Add(MakeShared<FJsonValueObject>(Item));
		}
		Result->SetArrayField(TEXT("parts"), MoveTemp(Parts));
		return ToJson(Result);
	}

	template <typename EditorType, typename AssetType>
	FString SetImage(AssetType& Source, FGuid Slot, const FChannel& Channel, FGuid Image, FName EditorName, const FText& Description)
	{
		FString Error;
		bool bChanged = false;
		if (!AssetMeshMaterialEdits::Set<EditorType>(Source, Slot, Channel.Field, Image, EditorName, Description, bChanged, Error))
		{
			return TEXT("Error: ") + Error;
		}
		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("source"), Source.GetPathName());
		Result->SetBoolField(TEXT("changed"), bChanged);
		Result->SetBoolField(TEXT("dirty"), Source.GetOutermost()->IsDirty());
		Result->SetObjectField(TEXT("material"),
			MaterialSummary(Source, Source.Data.Materials[AssetMeshMaterialEdits::FindUnique(Source.Data.Materials, Slot)]));
		return ToJson(Result);
	}

	template <typename EditorType, typename AssetType>
	FString SetPartMaterial(AssetType& Source, FGuid Part, FGuid Slot, FName EditorName, const FText& Description)
	{
		FString Error;
		bool bChanged = false;
		if (!AssetMeshMaterialEdits::Assign<EditorType>(Source, Part, Slot, EditorName, Description, bChanged, Error))
		{
			return TEXT("Error: ") + Error;
		}
		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("source"), Source.GetPathName());
		Result->SetStringField(TEXT("partId"), Part.ToString(EGuidFormats::Digits));
		Result->SetStringField(TEXT("materialId"), Slot.ToString(EGuidFormats::Digits));
		Result->SetBoolField(TEXT("changed"), bChanged);
		Result->SetBoolField(TEXT("dirty"), Source.GetOutermost()->IsDirty());
		return ToJson(Result);
	}
}

FString UAssetSourceEditorToolset::InspectMeshSourceMaterials(const FString& SourcePath)
{
	const UObject* Source = LoadMeshSource(SourcePath);
	if (const UCharacterAsset* Character = Cast<UCharacterAsset>(Source)) return Inspect(*Character, TEXT("Character"));
	if (const UObjectAsset* Object = Cast<UObjectAsset>(Source)) return Inspect(*Object, TEXT("Object"));
	return TEXT("Error: specify an exact Character or Object source asset path.");
}

FString UAssetSourceEditorToolset::ImportMeshSourceMaterialTextures(const FString& SourcePath, const FString& MaterialId,
	const FString& BaseColorFile, const FString& NormalFile, const FString& MetallicRoughnessFile, const FString& ExpectedOverride,
	const FString& RoughnessFile, const FString& MetallicFile)
{
	FGuid Slot;
	UObject* Source = LoadMeshSource(SourcePath);
	if (!Source || !FGuid::Parse(MaterialId, Slot) || !Slot.IsValid()) return TEXT("Error: invalid source or material ID.");
	FString Error;
	if (!AssetMeshMaterialImport::ImportSet(*Source, Slot, BaseColorFile, NormalFile, MetallicRoughnessFile, ExpectedOverride, Error, RoughnessFile, MetallicFile))
		return TEXT("Error: ") + Error;
	return InspectMeshSourceMaterials(SourcePath);
}

FString UAssetSourceEditorToolset::SetMeshSourceMaterialImage(const FString& SourcePath, const FString& MaterialId,
	const FString& Channel, const FString& ImageId)
{
	FGuid Slot, Image;
	if (!FGuid::Parse(MaterialId, Slot) || !Slot.IsValid() || (!ImageId.IsEmpty() && (!FGuid::Parse(ImageId, Image) || !Image.IsValid())))
	{
		return TEXT("Error: supply a material GUID and a source image GUID, or an empty image ID to clear the binding.");
	}
	const FChannel* Binding = nullptr;
	for (const FChannel& Entry : Channels)
	{
		if (!Channel.Equals(Entry.Name, ESearchCase::IgnoreCase)) continue;
		Binding = &Entry;
		break;
	}
	if (!Binding) return TEXT("Error: channel must be BaseColor, Normal, Roughness, Metallic or MetallicRoughness.");

	UObject* Source = LoadMeshSource(SourcePath);
	if (UCharacterAsset* Character = Cast<UCharacterAsset>(Source))
	{
		return SetImage<FCharacterEditor>(*Character, Slot, *Binding, Image, TEXT("CharacterEditor"),
			NSLOCTEXT("CharacterEditorSelectionDetails", "AssignMaterialImage", "Assign Character Material Image"));
	}
	if (UObjectAsset* Object = Cast<UObjectAsset>(Source))
	{
		return SetImage<FObjectEditor>(*Object, Slot, *Binding, Image, TEXT("ObjectEditor"),
			NSLOCTEXT("ObjectEditorSelectionDetails", "AssignMaterialImage", "Assign Object Material Image"));
	}
	return TEXT("Error: specify an exact Character or Object source asset path.");
}

FString UAssetSourceEditorToolset::SetMeshSourcePartMaterial(const FString& SourcePath, const FString& PartId, const FString& MaterialId)
{
	FGuid Part, Slot;
	if (!FGuid::Parse(PartId, Part) || !Part.IsValid() || !FGuid::Parse(MaterialId, Slot) || !Slot.IsValid())
	{
		return TEXT("Error: supply valid source mesh part and material GUIDs.");
	}
	UObject* Source = LoadMeshSource(SourcePath);
	if (UCharacterAsset* Character = Cast<UCharacterAsset>(Source))
	{
		return SetPartMaterial<FCharacterEditor>(*Character, Part, Slot, TEXT("CharacterEditor"),
			NSLOCTEXT("CharacterEditorSelectionDetails", "AssignMeshMaterial", "Assign Character Mesh Material"));
	}
	if (UObjectAsset* Object = Cast<UObjectAsset>(Source))
	{
		return SetPartMaterial<FObjectEditor>(*Object, Part, Slot, TEXT("ObjectEditor"),
			NSLOCTEXT("ObjectEditorSelectionDetails", "AssignMeshMaterial", "Assign Object Mesh Material"));
	}
	return TEXT("Error: specify an exact Character or Object source asset path.");
}
