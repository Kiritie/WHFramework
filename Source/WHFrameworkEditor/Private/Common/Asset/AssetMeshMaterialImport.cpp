#include "Common/Asset/AssetMeshMaterialImport.h"

#include "Character/Asset/CharacterAsset.h"
#include "Character/CharacterEditor.h"
#include "Common/Asset/AssetMeshMaterialEdits.h"
#include "Common/Asset/AssetSourceTextureEditor.h"
#include "Materials/MaterialInterface.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/ObjectEditor.h"

namespace
{
	template <typename EditorType, typename AssetType>
	bool ImportSurface(AssetType& Source, FGuid Id, const FString& Base, const FString& Normal, const FString& Packed,
		const FString& Roughness, const FString& Metallic, const FString& ExpectedOverride, FName EditorName, FString& Error)
	{
		using namespace AssetMeshMaterialEdits;
		auto& Data = Source.Data;
		const int32 Slot = FindUnique(Data.Materials, Id);
		if (Slot == INDEX_NONE || Source.GetManagedDirectory().IsEmpty() || Source.GetOutermost() == GetTransientPackage())
		{
			Error = TEXT("Specify a unique material ID on a content source.");
			return false;
		}
		FCharacterSourceMaterial Surface = Data.Materials[Slot];
		const auto* Override = Source.MaterialOverrides.Find(Surface.Name);
		if (!Surface.SharedMaterial.IsNull() || (Override ? ExpectedOverride.IsEmpty() ||
			Override->ToSoftObjectPath().ToString() != ExpectedOverride : !ExpectedOverride.IsEmpty()) ||
			Data.Materials.ContainsByPredicate([&](const auto& Other) { return Other.Id != Id && Other.Name == Surface.Name; }))
		{
			Error = TEXT("Shared material, duplicate slot name or unexpected override. Inspect the source and supply the exact override path to remove.");
			return false;
		}
		const bool bSeparate = !Roughness.IsEmpty() || !Metallic.IsEmpty();
		if (Base.IsEmpty() && Normal.IsEmpty() && Packed.IsEmpty() && !bSeparate)
		{
			Error = TEXT("Specify at least one texture file.");
			return false;
		}
		if (Override && (Base.IsEmpty() || Normal.IsEmpty() || (Packed.IsEmpty() && (Roughness.IsEmpty() || Metallic.IsEmpty()))))
		{
			Error = TEXT("Replacing a material override requires a complete PBR set.");
			return false;
		}
		if ((!Packed.IsEmpty() && (bSeparate || Surface.MetallicTexture != INDEX_NONE || Surface.RoughnessTexture != INDEX_NONE)) ||
			(bSeparate && Surface.MetallicRoughnessTexture != INDEX_NONE))
		{
			Error = TEXT("Packed and separate scalar bindings cannot be mixed.");
			return false;
		}

		// Decode and validate the whole set before touching the source or its override.
		FCharacterSourceTexture Images[5];
		const FString* Files[] = {&Base, &Normal, &Packed, &Roughness, &Metallic};
		int32* Indices[] = {&Surface.BaseColorTexture, &Surface.NormalTexture, &Surface.MetallicRoughnessTexture,
			&Surface.RoughnessTexture, &Surface.MetallicTexture};
		const TextureCompressionSettings Compression[] = {TC_Default, TC_Normalmap, TC_Masks, TC_Masks, TC_Masks};
		int32 Next = Data.Textures.Num();
		for (int32 Role = 0; Role < UE_ARRAY_COUNT(Files); ++Role)
		{
			if (Files[Role]->IsEmpty()) continue;
			auto& Image = Images[Role];
			if (!AssetSourceTextureEditor::ReadImageFile(*Files[Role], Image, Error))
			{
				Error = *Files[Role] + TEXT(": ") + Error;
				return false;
			}
			Image.bSRGB = Role == 0;
			Image.Compression = Compression[Role];
			int32& Index = *Indices[Role];
			const bool bNewBinding = Index == INDEX_NONE;
			if (bNewBinding)
			{
				// Legacy imports can have a decoded image in the list without a slot connection.
				// A matching filename alone is insufficient to replace a hand-edited image.
				Index = Data.Textures.IndexOfByPredicate([&](const auto& Other)
				{
					return Other.Name == Image.Name && Other.Width == Image.Width && Other.Height == Image.Height &&
						Other.Format == Image.Format && Other.Pixels == Image.Pixels;
				});
			}
			for (int32 Prior = 0; Prior < UE_ARRAY_COUNT(Files); ++Prior)
			{
				if (Prior == Role) continue;
				if ((Prior < Role && Image.Name == Images[Prior].Name) || (Index != INDEX_NONE && Index == *Indices[Prior]))
				{
					Error = TEXT("Each texture role needs a distinct name and binding.");
					return false;
				}
			}
			if (Data.Textures.ContainsByPredicate([&](const auto& Other) { return Other.Name == Image.Name && &Other !=
				(Data.Textures.IsValidIndex(Index) ? &Data.Textures[Index] : nullptr); }))
			{
				Error = TEXT("Image name already belongs to a different source image: ") + Image.Name.ToString();
				return false;
			}
			if (bNewBinding)
			{
				if (Role == 1) Surface.NormalUV = Surface.BaseColorUV;
				if (Role == 3) Surface.Roughness = 1.f;
				if (Role == 4) Surface.Metallic = 1.f;
				if (Role == 2)
				{
					Surface.MetallicRoughnessUV = Surface.BaseColorUV;
					Surface.Metallic = Surface.Roughness = 1.f;
				}
			}
			if (Index == INDEX_NONE)
			{
				Index = Next++;
				Image.Id = FGuid::NewGuid();
				continue;
			}
			if (!Data.Textures.IsValidIndex(Index) || FindUnique(Data.Textures, Data.Textures[Index].Id) != Index ||
				Data.Materials.ContainsByPredicate([&](const auto& Other)
				{
					return Other.Id != Id && (Other.BaseColorTexture == Index || Other.NormalTexture == Index ||
						Other.MetallicTexture == Index || Other.RoughnessTexture == Index || Other.MetallicRoughnessTexture == Index);
				}))
			{
				Error = TEXT("Cannot replace an invalid or shared source image in a single-slot import.");
				return false;
			}
			Image.Id = Data.Textures[Index].Id;
			Image.bVisible = Data.Textures[Index].bVisible;
		}

		Source.SetFlags(RF_Transactional);
		const FScopedTransaction Transaction(NSLOCTEXT("AssetMeshMaterialImport", "Import", "Import Material Textures"));
		Source.Modify();
		Data.Textures.SetNum(Next);
		for (int32 Role = 0; Role < UE_ARRAY_COUNT(Files); ++Role)
			if (!Files[Role]->IsEmpty()) Data.Textures[*Indices[Role]] = MoveTemp(Images[Role]);
		Data.Materials[Slot] = Surface;
		if (Override) Source.MaterialOverrides.Remove(Surface.Name);
		Source.MarkPackageDirty();
		UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		IAssetEditorInstance* Instance = Editors ? Editors->FindEditorForAsset(&Source, false) : nullptr;
		if (Instance && Instance->GetEditorName() == EditorName)
			static_cast<EditorType*>(Instance)->RefreshAfterMaterialImport();
		return true;
	}
}

bool AssetMeshMaterialImport::ImportSet(UObject& Source, FGuid MaterialId, const FString& BaseColorFile,
	const FString& NormalFile, const FString& MetallicRoughnessFile, const FString& ExpectedOverride, FString& Error,
	const FString& RoughnessFile, const FString& MetallicFile)
{
	Error.Reset();
	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		Error = TEXT("Import source images outside PIE on the editor thread.");
		return false;
	}
	if (auto* Character = Cast<UCharacterAsset>(&Source))
		return ImportSurface<FCharacterEditor>(*Character, MaterialId, BaseColorFile, NormalFile, MetallicRoughnessFile,
			RoughnessFile, MetallicFile, ExpectedOverride, TEXT("CharacterEditor"), Error);
	if (auto* Object = Cast<UObjectAsset>(&Source))
		return ImportSurface<FObjectEditor>(*Object, MaterialId, BaseColorFile, NormalFile, MetallicRoughnessFile,
			RoughnessFile, MetallicFile, ExpectedOverride, TEXT("ObjectEditor"), Error);
	Error = TEXT("Select a Character or Object source.");
	return false;
}
