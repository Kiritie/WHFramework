#include "Scene/Object/ObjectEditor.h"

#include "Async/Async.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Outliner/SObjectOutliner.h"
#include "Editor.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "ScopedTransaction.h"

#define LOCTEXT_NAMESPACE "ObjectEditorOutliner"

namespace
{
	class FObjectAssetChange final : public FCommandChange
	{
	public:
		FObjectAssetChange(TFunction<void(UObjectAsset&)> InApply, TFunction<void(UObjectAsset&)> InRevert)
			: ApplyEdit(MoveTemp(InApply)), RevertEdit(MoveTemp(InRevert))
		{
		}

		virtual void Apply(UObject* Object) override { ApplyEdit(*CastChecked<UObjectAsset>(Object)); }
		virtual void Revert(UObject* Object) override { RevertEdit(*CastChecked<UObjectAsset>(Object)); }
		virtual FString ToString() const override { return TEXT("Object asset object property"); }
		virtual SIZE_T GetSize() const override { return sizeof(*this); }

	private:
		TFunction<void(UObjectAsset&)> ApplyEdit;
		TFunction<void(UObjectAsset&)> RevertEdit;
	};

	struct ObjectFItemFlags
	{
		bool* Visible = nullptr;
		bool* Locked = nullptr;
	};

	template <typename EntryType>
	EntryType* ObjectFindEntry(TArray<EntryType>& Entries, FGuid Id)
	{
		return Entries.FindByPredicate([Id](const EntryType& Entry) { return Entry.Id == Id; });
	}

	template <typename EntryType>
	ObjectFItemFlags ObjectResolveLock(TArray<EntryType>& Entries, FGuid Id)
	{
		EntryType* Entry = ObjectFindEntry(Entries, Id);
		return {nullptr, Entry ? &Entry->bLocked : nullptr};
	}

	ObjectFItemFlags ObjectResolveItemFlags(UObjectAsset& Source, const FObjectOutlinerItemKey& Item)
	{
		switch (Item.Type)
		{
		case EObjectOutlinerItemType::Part:
			if (FCharacterSourceMeshPart* Part = ObjectFindEntry(Source.Data.Parts, Item.Id))
			{
				return {&Part->bVisible, &Part->bLocked};
			}
			return {};
		case EObjectOutlinerItemType::Bone:
			return ObjectResolveLock(Source.Data.Bones, Item.Id);
		case EObjectOutlinerItemType::Animation:
			return ObjectResolveLock(Source.Data.Animations, Item.Id);
		case EObjectOutlinerItemType::Socket:
			return ObjectResolveLock(Source.Data.Sockets, Item.Id);
		case EObjectOutlinerItemType::IK:
			return ObjectResolveLock(Source.Data.RuntimeIKChains, Item.Id);
		case EObjectOutlinerItemType::Collision:
			return ObjectResolveLock(Source.Data.Collision, Item.Id);
		case EObjectOutlinerItemType::ReferenceImage:
			return {Source.ReferenceImages.IsValidIndex(Item.ImageIndex) ? &Source.ReferenceImages[Item.ImageIndex].bVisible : nullptr, nullptr};
		default:
			return {};
		}
	}

	bool ObjectCanEditOutliner()
	{
		return GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor;
	}
}

void FObjectEditor::CommitObjectEdit(const FText& Description, TFunction<void(UObjectAsset&)> Apply,
	TFunction<void(UObjectAsset&)> Revert)
{
	const FScopedTransaction Transaction(Description);
	auto Change = MakeUnique<FObjectAssetChange>(MoveTemp(Apply), MoveTemp(Revert));
	Change->Apply(Source);
	if (GUndo && Source->HasAnyFlags(RF_Transactional))
	{
		GUndo->StoreUndo(Source, MoveTemp(Change));
	}
	Source->MarkPackageDirty();
}

FObjectOutlinerItemState FObjectEditor::ReadOutlinerItemState(const FObjectOutlinerItemKey& Item) const
{
	const ObjectFItemFlags Flags = Source ? ObjectResolveItemFlags(*Source, Item) : ObjectFItemFlags{};
	return {!Flags.Visible || *Flags.Visible, Flags.Locked && *Flags.Locked, Source && ObjectCanEditOutliner()};
}

bool FObjectEditor::RenameOutlinerItem(const FObjectOutlinerItemKey& Item, FName Name, FText& Error, bool bCommit)
{
	const FObjectOutlinerItemState State = ReadOutlinerItemState(Item);
	if (!State.bCanEdit || State.bLocked || Name.IsNone())
	{
		Error = LOCTEXT("CannotRename", "This item cannot be renamed.");
		return false;
	}
	bool bChanged = false;
	const auto Rename = [this, Name, &Error, bCommit, &bChanged](auto Locate, auto Member, bool bDuplicate = false)
	{
		const auto* Entry = Locate(*Source);
		if (!Entry || bDuplicate)
		{
			Error = LOCTEXT("DuplicateName", "Choose a unique name for this type of item.");
			return false;
		}
		const FName Previous = Entry->*Member;
		if (bCommit && Previous != Name)
		{
			const auto Set = [Locate, Member](FName Value)
			{
				return [Locate, Member, Value](UObjectAsset& Asset)
				{
					if (auto* Target = Locate(Asset)) Target->*Member = Value;
				};
			};
			CommitObjectEdit(LOCTEXT("Rename", "Rename Object Item"), Set(Name), Set(Previous));
			bChanged = true;
		}
		return true;
	};
	const auto RenameEntry = [&Rename, &Item, Name](auto Field, auto Member, auto& Entries, bool bUnique)
	{
		const auto Locate = [Field, Id = Item.Id](UObjectAsset& Asset)
		{
			return ObjectFindEntry(Asset.Data.*Field, Id);
		};
		return Rename(Locate, Member, bUnique && Entries.ContainsByPredicate([&Item, Name, Member](const auto& Entry)
		{
			return Entry.Id != Item.Id && Entry.*Member == Name;
		}));
	};
	FCharacterSourceData& Data = Source->Data;
	bool bRenamed = false;
	switch (Item.Type)
	{
	case EObjectOutlinerItemType::Part:
		bRenamed = RenameEntry(&FCharacterSourceData::Parts, &FCharacterSourceMeshPart::Name, Data.Parts, false);
		break;
	case EObjectOutlinerItemType::Bone:
	{
		const FCharacterSourceBone* Bone = ObjectFindEntry(Data.Bones, Item.Id);
		const bool bSelected = Bone && Bone->Name == SelectedBone;
		bRenamed = RenameEntry(&FCharacterSourceData::Bones, &FCharacterSourceBone::Name, Data.Bones, true);
		if (bRenamed && bCommit && bSelected) SelectedBone = Name;
		break;
	}
	case EObjectOutlinerItemType::Animation:
		bRenamed = RenameEntry(&FCharacterSourceData::Animations, &FAnimationAuthoringClip::Name, Data.Animations, true);
		break;
	case EObjectOutlinerItemType::Socket:
		bRenamed = RenameEntry(&FCharacterSourceData::Sockets, &FVoxelAssetSocket::Name, Data.Sockets, true);
		break;
	case EObjectOutlinerItemType::IK:
		bRenamed = RenameEntry(&FCharacterSourceData::RuntimeIKChains, &FVoxelAssetIKChain::Goal, Data.RuntimeIKChains, true);
		break;
	case EObjectOutlinerItemType::Collision:
		bRenamed = RenameEntry(&FCharacterSourceData::Collision, &FVoxelAssetCollision::Name, Data.Collision, false);
		break;
	case EObjectOutlinerItemType::Pose:
		bRenamed = RenameEntry(&FCharacterSourceData::Poses, &FVoxelAssetPose::Name, Data.Poses, true);
		break;
	case EObjectOutlinerItemType::Material:
	{
		if (!Data.Materials.IsValidIndex(Item.ImageIndex))
		{
			Error = LOCTEXT("MissingMaterial", "This material slot no longer exists.");
			return false;
		}
		const FName Previous = Data.Materials[Item.ImageIndex].Name;
		if (Previous != Name && (Source->MaterialOverrides.Contains(Name) || Data.Materials.ContainsByPredicate(
			[Name](const FCharacterSourceMaterial& Material) { return Material.Name == Name; })))
		{
			Error = LOCTEXT("DuplicateMaterial", "Choose a unique material slot name.");
			return false;
		}
		if (bCommit && Previous != Name)
		{
			const auto Set = [Index = Item.ImageIndex](FName From, FName To)
			{
				return [Index, From, To](UObjectAsset& Asset)
				{
					if (!Asset.Data.Materials.IsValidIndex(Index) || Asset.Data.Materials[Index].Name != From)
					{
						return;
					}
					Asset.Data.Materials[Index].Name = To;
					TSoftObjectPtr<UMaterialInterface> Override;
					if (Asset.MaterialOverrides.RemoveAndCopyValue(From, Override))
					{
						Asset.MaterialOverrides.Add(To, MoveTemp(Override));
					}
				};
			};
			CommitObjectEdit(LOCTEXT("RenameMaterial", "Rename Object Material"), Set(Previous, Name), Set(Name, Previous));
			bChanged = true;
		}
		bRenamed = true;
		break;
	}
	case EObjectOutlinerItemType::Texture:
	case EObjectOutlinerItemType::ReferenceImage:
		bRenamed = Rename([Index = Item.ImageIndex, bReference = Item.Type == EObjectOutlinerItemType::ReferenceImage]
			(UObjectAsset& Asset) -> FAssetSourceTexture*
			{
				if (bReference) return Asset.ReferenceImages.IsValidIndex(Index) ? &Asset.ReferenceImages[Index] : nullptr;
				return Asset.Data.Textures.IsValidIndex(Index) ? &Asset.Data.Textures[Index] : nullptr;
			}, &FAssetSourceTexture::Name);
		break;
	}
	if (bChanged)
	{
		AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FObjectEditor>(SharedThis(this)), Item, Name]
		{
			if (const TSharedPtr<FObjectEditor> Editor = Weak.Pin())
			{
				if (Item.Type == EObjectOutlinerItemType::Bone)
				{
					Editor->Refresh();
				}
				else if (Item.Type == EObjectOutlinerItemType::Animation)
				{
					Editor->RefreshSourcePanels();
				}
				else
				{
					if (Item.Type == EObjectOutlinerItemType::Part && Editor->SelectedMeshPart == Item.Id)
					{
						Editor->SelectedMeshPartName = Name;
					}
					if (Editor->Outliner)
					{
						Editor->Outliner->Refresh(*Editor->Source);
					}
					Editor->RefreshSelectionDetails();
					Editor->RefreshBuildReferences();
				}
			}
		});
	}
	return bRenamed;
}

void FObjectEditor::SetOutlinerItemVisibility(const FObjectOutlinerItemKey& Item, bool bVisible)
{
	if (!Source || !ObjectCanEditOutliner())
	{
		return;
	}
	const bool* Visible = ObjectResolveItemFlags(*Source, Item).Visible;
	if (!Visible || *Visible == bVisible)
	{
		return;
	}
	const auto SetVisibility = [Item](bool bNewValue)
	{
		return [Item, bNewValue](UObjectAsset& Asset)
		{
			if (bool* Target = ObjectResolveItemFlags(Asset, Item).Visible)
			{
				*Target = bNewValue;
			}
		};
	};
	CommitObjectEdit(LOCTEXT("SetVisibility", "Set Object Outliner Visibility"),
		SetVisibility(bVisible), SetVisibility(*Visible));
	if (Item.Type == EObjectOutlinerItemType::Part)
	{
		RefreshPartVisibility();
	}
	else if (bSelectedImageIsReference && Item.ImageIndex == SelectedImageIndex)
	{
		RefreshImagePreview();
		RefreshSelectionDetails();
	}
}

bool FObjectEditor::IsRigAttachmentLocked(EObjectOutlinerAttachment Kind, FGuid Id) const
{
	switch (Kind)
	{
	case EObjectOutlinerAttachment::Socket:
		return ReadOutlinerItemState({EObjectOutlinerItemType::Socket, Id}).bLocked;
	case EObjectOutlinerAttachment::IK:
		return ReadOutlinerItemState({EObjectOutlinerItemType::IK, Id}).bLocked;
	case EObjectOutlinerAttachment::Collision:
		return ReadOutlinerItemState({EObjectOutlinerItemType::Collision, Id}).bLocked;
	default:
		return false;
	}
}

#undef LOCTEXT_NAMESPACE
