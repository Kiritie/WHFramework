#pragma once

#include "Common/Asset/AssetMeshSourceData.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Editor.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"

namespace AssetMeshMaterialEdits
{
	using FField = int32 FCharacterSourceMaterial::*;
	// The command refreshes its affected editor directly during apply, undo and redo.
	inline constexpr TCHAR TransactionContext[] = TEXT("AssetMeshMaterialEdit");

	inline TBitArray<> MeshBranch(const FCharacterSourceData& Data, int32 Root)
	{
		TBitArray<> Branch(false, Data.Parts.Num());
		for (int32 Index = Root; Index < Data.Parts.Num(); ++Index)
		{
			const int32 Parent = Data.Parts[Index].Parent;
			Branch[Index] = Index == Root || (Parent >= 0 && Parent < Index && Branch[Parent]);
		}
		return Branch;
	}

	inline bool CanAssignMeshMaterial(const FCharacterSourceData& Data, int32 Root)
	{
		if (!Data.Parts.IsValidIndex(Root) || AssetMeshSourceGeometry::IsPartLocked(Data, Root)) return false;
		const TBitArray<> Branch = MeshBranch(Data, Root);
		for (TConstSetBitIterator<> It(Branch); It; ++It)
		{
			if (Data.Parts[It.GetIndex()].bLocked) return false;
		}
		return true;
	}

	template <typename AssetType>
	bool CanEditMaterial(const AssetType& Source, const FCharacterSourceMaterial& Material)
	{
		return Material.Id.IsValid() && Material.SharedMaterial.IsNull() && !Source.MaterialOverrides.Contains(Material.Name);
	}

	template <typename EntryType>
	int32 FindUnique(const TArray<EntryType>& Entries, FGuid Id)
	{
		if (!Id.IsValid()) return INDEX_NONE;
		int32 Result = INDEX_NONE;
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			if (Entries[Index].Id != Id) continue;
			if (Result != INDEX_NONE) return INDEX_NONE;
			Result = Index;
		}
		return Result;
	}

	template <typename AssetType, typename EditorType>
	class FImageChange final : public FCommandChange
	{
	public:
		FImageChange(FGuid InMaterial, FField InField, int32 InOld, int32 InNew, FName InEditorName)
			: Material(InMaterial), Field(InField), OldIndex(InOld), NewIndex(InNew), EditorName(InEditorName)
		{
		}

		void Apply(UObject* Object) override { Write(Object, NewIndex); }
		void Revert(UObject* Object) override { Write(Object, OldIndex); }
		FString ToString() const override { return TEXT("Mesh source material image"); }
		SIZE_T GetSize() const override { return sizeof(*this); }

	private:
		void Write(UObject* Object, int32 Index) const
		{
			AssetType& Source = *CastChecked<AssetType>(Object);
			const int32 Slot = FindUnique(Source.Data.Materials, Material);
			if (Slot == INDEX_NONE) return;
			Source.Data.Materials[Slot].*Field = Index;
			UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
			IAssetEditorInstance* Instance = Editors ? Editors->FindEditorForAsset(&Source, false) : nullptr;
			if (Instance && Instance->GetEditorName() == EditorName)
			{
				static_cast<EditorType*>(Instance)->RefreshSourceMaterialImage(Material, Field == &FCharacterSourceMaterial::BaseColorTexture);
			}
		}

		FGuid Material;
		FField Field;
		int32 OldIndex;
		int32 NewIndex;
		FName EditorName;
	};

	inline void Commit(UObject& Source, TUniquePtr<FCommandChange> Change, const FText& Description)
	{
		Source.SetFlags(RF_Transactional);
		const FScopedTransaction Transaction(TransactionContext, Description, &Source);
		Change->Apply(&Source);
		if (GUndo) GUndo->StoreUndo(&Source, MoveTemp(Change));
		Source.MarkPackageDirty();
	}

	template <typename EditorType, typename AssetType>
	bool Set(AssetType& Source, FGuid MaterialId, FField Field, FGuid ImageId, FName EditorName,
		const FText& Description, bool& bChanged, FString& Error)
	{
		bChanged = false;
		if (!Field || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
		{
			Error = TEXT("Select a source material image field outside PIE.");
			return false;
		}
		const int32 Slot = FindUnique(Source.Data.Materials, MaterialId);
		if (Slot == INDEX_NONE)
		{
			Error = TEXT("The material ID must identify exactly one source slot.");
			return false;
		}
		const FCharacterSourceMaterial& Material = Source.Data.Materials[Slot];
		if (!CanEditMaterial(Source, Material))
		{
			Error = TEXT("A shared or overridden slot uses an external material and has no editable source image binding.");
			return false;
		}
		const int32 Index = FindUnique(Source.Data.Textures, ImageId);
		if (ImageId.IsValid() && Index == INDEX_NONE)
		{
			Error = TEXT("The image ID must identify exactly one image in the same source.");
			return false;
		}
		const int32 Previous = Material.*Field;
		if (Previous != Index)
		{
			Commit(Source, MakeUnique<FImageChange<AssetType, EditorType>>(MaterialId, Field, Previous, Index, EditorName), Description);
			bChanged = true;
		}
		return true;
	}

	template <typename AssetType, typename EditorType>
	class FMeshMaterialChange final : public FCommandChange
	{
	public:
		FMeshMaterialChange(int32 InMaterial, FName InEditorName) : Material(InMaterial), EditorName(InEditorName) {}
		void Apply(UObject* Object) override { Write(Object, true); }
		void Revert(UObject* Object) override { Write(Object, false); }
		FString ToString() const override { return TEXT("Mesh source part material"); }
		SIZE_T GetSize() const override { return sizeof(*this) + Parts.GetAllocatedSize() + Faces.GetAllocatedSize(); }

		TArray<TPair<int32, int32>> Parts;
		TArray<TPair<int32, int32>> Faces;

	private:
		void Write(UObject* Object, bool bApply) const
		{
			AssetType& Source = *CastChecked<AssetType>(Object);
			for (const auto& Entry : Parts) Source.Data.Parts[Entry.Key].Material = bApply ? Material : Entry.Value;
			for (const auto& Entry : Faces) Source.Data.Faces[Entry.Key].Material = bApply ? Material : Entry.Value;
			UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
			IAssetEditorInstance* Instance = Editors ? Editors->FindEditorForAsset(&Source, false) : nullptr;
			if (Instance && Instance->GetEditorName() == EditorName)
			{
				static_cast<EditorType*>(Instance)->RefreshSourceMeshMaterial();
			}
		}

		int32 Material;
		FName EditorName;
	};

	template <typename EditorType, typename AssetType>
	bool Assign(AssetType& Source, FGuid PartId, FGuid MaterialId, FName EditorName,
		const FText& Description, bool& bChanged, FString& Error)
	{
		bChanged = false;
		if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
		{
			Error = TEXT("Assign source mesh materials outside PIE.");
			return false;
		}
		const FCharacterSourceData& Data = Source.Data;
		const int32 Material = FindUnique(Data.Materials, MaterialId);
		const int32 Root = FindUnique(Data.Parts, PartId);
		if (Material == INDEX_NONE || !CanAssignMeshMaterial(Data, Root))
		{
			Error = TEXT("Select a unique source material and a unique unlocked mesh part with no locked descendants.");
			return false;
		}
		const TBitArray<> Branch = MeshBranch(Data, Root);
		auto Change = MakeUnique<FMeshMaterialChange<AssetType, EditorType>>(Material, EditorName);
		for (TConstSetBitIterator<> It(Branch); It; ++It)
		{
			const int32 Index = It.GetIndex();
			const FCharacterSourceMeshPart& Part = Data.Parts[Index];
			if ((Part.Kind == ECharacterSourceMeshPartKind::Section || Part.Material != INDEX_NONE) && Part.Material != Material)
			{
				Change->Parts.Emplace(Index, Part.Material);
			}
		}
		for (int32 Index = 0; Index < Data.Faces.Num(); ++Index)
		{
			const FCharacterSourceFace& Face = Data.Faces[Index];
			if (Face.Material != Material && Data.Parts.IsValidIndex(Face.Part) && Branch[Face.Part])
			{
				Change->Faces.Emplace(Index, Face.Material);
			}
		}
		bChanged = !Change->Parts.IsEmpty() || !Change->Faces.IsEmpty();
		if (bChanged) Commit(Source, MoveTemp(Change), Description);
		return true;
	}
}
