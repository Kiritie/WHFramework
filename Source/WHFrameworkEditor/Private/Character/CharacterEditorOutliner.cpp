#include "Character/CharacterEditor.h"

#include "Async/Async.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Outliner/SCharacterOutliner.h"
#include "Editor.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "ScopedTransaction.h"

#define LOCTEXT_NAMESPACE "CharacterEditorOutliner"

namespace
{
	class FCharacterObjectChange final : public FCommandChange
	{
	public:
		FCharacterObjectChange(TFunction<void(UCharacterAsset&)> InApply, TFunction<void(UCharacterAsset&)> InRevert)
			: ApplyEdit(MoveTemp(InApply)), RevertEdit(MoveTemp(InRevert))
		{
		}

		virtual void Apply(UObject* Object) override { ApplyEdit(*CastChecked<UCharacterAsset>(Object)); }
		virtual void Revert(UObject* Object) override { RevertEdit(*CastChecked<UCharacterAsset>(Object)); }
		virtual FString ToString() const override { return TEXT("Character asset object property"); }
		virtual SIZE_T GetSize() const override { return sizeof(*this); }

	private:
		TFunction<void(UCharacterAsset&)> ApplyEdit;
		TFunction<void(UCharacterAsset&)> RevertEdit;
	};

	struct FItemFlags
	{
		bool* Visible = nullptr;
		bool* Locked = nullptr;
	};

	template <typename EntryType>
	EntryType* FindEntry(TArray<EntryType>& Entries, FGuid Id)
	{
		return Entries.FindByPredicate([Id](const EntryType& Entry) { return Entry.Id == Id; });
	}

	template <typename EntryType>
	FItemFlags ResolveLock(TArray<EntryType>& Entries, FGuid Id)
	{
		EntryType* Entry = FindEntry(Entries, Id);
		return {nullptr, Entry ? &Entry->bLocked : nullptr};
	}

	FItemFlags ResolveItemFlags(UCharacterAsset& Source, const FCharacterOutlinerItemKey& Item)
	{
		switch (Item.Type)
		{
		case ECharacterOutlinerItemType::Part:
			if (FCharacterSourceMeshPart* Part = FindEntry(Source.Data.Parts, Item.Id))
			{
				return {&Part->bVisible, &Part->bLocked};
			}
			return {};
		case ECharacterOutlinerItemType::Bone:
			return ResolveLock(Source.Data.Bones, Item.Id);
		case ECharacterOutlinerItemType::Animation:
			return ResolveLock(Source.Data.Animations, Item.Id);
		case ECharacterOutlinerItemType::Socket:
			return ResolveLock(Source.Data.Sockets, Item.Id);
		case ECharacterOutlinerItemType::IK:
			return ResolveLock(Source.Data.RuntimeIKChains, Item.Id);
		case ECharacterOutlinerItemType::Collision:
			return ResolveLock(Source.Data.Collision, Item.Id);
		case ECharacterOutlinerItemType::ReferenceImage:
			return {Source.ReferenceImages.IsValidIndex(Item.ImageIndex) ? &Source.ReferenceImages[Item.ImageIndex].bVisible : nullptr, nullptr};
		default:
			return {};
		}
	}

	bool CanEditOutliner()
	{
		return GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor;
	}
}

void FCharacterEditor::CommitObjectEdit(const FText& Description, TFunction<void(UCharacterAsset&)> Apply,
	TFunction<void(UCharacterAsset&)> Revert)
{
	const FScopedTransaction Transaction(Description);
	auto Change = MakeUnique<FCharacterObjectChange>(MoveTemp(Apply), MoveTemp(Revert));
	Change->Apply(Source);
	if (GUndo && Source->HasAnyFlags(RF_Transactional))
	{
		GUndo->StoreUndo(Source, MoveTemp(Change));
	}
	Source->MarkPackageDirty();
}

FCharacterOutlinerItemState FCharacterEditor::ReadOutlinerItemState(const FCharacterOutlinerItemKey& Item) const
{
	const FItemFlags Flags = Source ? ResolveItemFlags(*Source, Item) : FItemFlags{};
	return {!Flags.Visible || *Flags.Visible, Flags.Locked && *Flags.Locked, Source && CanEditOutliner()};
}

bool FCharacterEditor::RenameOutlinerItem(const FCharacterOutlinerItemKey& Item, FName Name, FText& Error, bool bCommit)
{
	const FCharacterOutlinerItemState State = ReadOutlinerItemState(Item);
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
				return [Locate, Member, Value](UCharacterAsset& Asset)
				{
					if (auto* Target = Locate(Asset)) Target->*Member = Value;
				};
			};
			CommitObjectEdit(LOCTEXT("Rename", "Rename Character Item"), Set(Name), Set(Previous));
			bChanged = true;
		}
		return true;
	};
	const auto RenameEntry = [&Rename, &Item, Name](auto Field, auto Member, auto& Entries, bool bUnique)
	{
		const auto Locate = [Field, Id = Item.Id](UCharacterAsset& Asset)
		{
			return FindEntry(Asset.Data.*Field, Id);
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
	case ECharacterOutlinerItemType::Part:
		bRenamed = RenameEntry(&FCharacterSourceData::Parts, &FCharacterSourceMeshPart::Name, Data.Parts, false);
		break;
	case ECharacterOutlinerItemType::Bone:
	{
		const FCharacterSourceBone* Bone = FindEntry(Data.Bones, Item.Id);
		const bool bSelected = Bone && Bone->Name == SelectedBone;
		bRenamed = RenameEntry(&FCharacterSourceData::Bones, &FCharacterSourceBone::Name, Data.Bones, true);
		if (bRenamed && bCommit && bSelected) SelectedBone = Name;
		break;
	}
	case ECharacterOutlinerItemType::Animation:
		bRenamed = RenameEntry(&FCharacterSourceData::Animations, &FAnimationAuthoringClip::Name, Data.Animations, true);
		break;
	case ECharacterOutlinerItemType::Socket:
		bRenamed = RenameEntry(&FCharacterSourceData::Sockets, &FVoxelAssetSocket::Name, Data.Sockets, true);
		break;
	case ECharacterOutlinerItemType::IK:
		bRenamed = RenameEntry(&FCharacterSourceData::RuntimeIKChains, &FVoxelAssetIKChain::Goal, Data.RuntimeIKChains, true);
		break;
	case ECharacterOutlinerItemType::Collision:
		bRenamed = RenameEntry(&FCharacterSourceData::Collision, &FVoxelAssetCollision::Name, Data.Collision, false);
		break;
	case ECharacterOutlinerItemType::Pose:
		bRenamed = RenameEntry(&FCharacterSourceData::Poses, &FVoxelAssetPose::Name, Data.Poses, true);
		break;
	case ECharacterOutlinerItemType::Material:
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
				return [Index, From, To](UCharacterAsset& Asset)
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
			CommitObjectEdit(LOCTEXT("RenameMaterial", "Rename Character Material"), Set(Previous, Name), Set(Name, Previous));
			bChanged = true;
		}
		bRenamed = true;
		break;
	}
	case ECharacterOutlinerItemType::Texture:
	case ECharacterOutlinerItemType::ReferenceImage:
		bRenamed = Rename([Index = Item.ImageIndex, bReference = Item.Type == ECharacterOutlinerItemType::ReferenceImage]
			(UCharacterAsset& Asset) -> FAssetSourceTexture*
			{
				if (bReference) return Asset.ReferenceImages.IsValidIndex(Index) ? &Asset.ReferenceImages[Index] : nullptr;
				return Asset.Data.Textures.IsValidIndex(Index) ? &Asset.Data.Textures[Index] : nullptr;
			}, &FAssetSourceTexture::Name);
		break;
	}
	if (bChanged)
	{
		AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FCharacterEditor>(SharedThis(this)), Item, Name]
		{
			if (const TSharedPtr<FCharacterEditor> Editor = Weak.Pin())
			{
				if (Item.Type == ECharacterOutlinerItemType::Bone)
				{
					Editor->Refresh();
				}
				else if (Item.Type == ECharacterOutlinerItemType::Animation)
				{
					Editor->RefreshSourcePanels();
				}
				else
				{
					if (Item.Type == ECharacterOutlinerItemType::Part && Editor->SelectedMeshPart == Item.Id)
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

void FCharacterEditor::SetOutlinerItemVisibility(const FCharacterOutlinerItemKey& Item, bool bVisible)
{
	if (!Source || !CanEditOutliner())
	{
		return;
	}
	const bool* Visible = ResolveItemFlags(*Source, Item).Visible;
	if (!Visible || *Visible == bVisible)
	{
		return;
	}
	const auto SetVisibility = [Item](bool bNewValue)
	{
		return [Item, bNewValue](UCharacterAsset& Asset)
		{
			if (bool* Target = ResolveItemFlags(Asset, Item).Visible)
			{
				*Target = bNewValue;
			}
		};
	};
	CommitObjectEdit(LOCTEXT("SetVisibility", "Set Character Outliner Visibility"),
		SetVisibility(bVisible), SetVisibility(*Visible));
	if (Item.Type == ECharacterOutlinerItemType::Part)
	{
		RefreshPartVisibility();
	}
	else if (bSelectedImageIsReference && Item.ImageIndex == SelectedImageIndex)
	{
		RefreshImagePreview();
		RefreshSelectionDetails();
	}
}

bool FCharacterEditor::IsRigAttachmentLocked(ECharacterOutlinerAttachment Kind, FGuid Id) const
{
	switch (Kind)
	{
	case ECharacterOutlinerAttachment::Socket:
		return ReadOutlinerItemState({ECharacterOutlinerItemType::Socket, Id}).bLocked;
	case ECharacterOutlinerAttachment::IK:
		return ReadOutlinerItemState({ECharacterOutlinerItemType::IK, Id}).bLocked;
	case ECharacterOutlinerAttachment::Collision:
		return ReadOutlinerItemState({ECharacterOutlinerItemType::Collision, Id}).bLocked;
	default:
		return false;
	}
}

#undef LOCTEXT_NAMESPACE
