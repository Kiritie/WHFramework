#include "Character/CharacterEditor.h"

#include <type_traits>

#include "Async/Async.h"
#include "Character/Asset/CharacterAsset.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Character/Outliner/SCharacterOutliner.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"

#define LOCTEXT_NAMESPACE "CharacterEditorAttachments"

namespace
{
	template <typename EntryType>
	const EntryType* FindAttachment(const TArray<EntryType>& Entries, FGuid Id)
	{
		return Entries.FindByPredicate([Id](const EntryType& Entry) { return Entry.Id == Id; });
	}

	template <typename EntryType>
	TSharedPtr<FStructOnScope> MakeAttachmentDetails(const TArray<EntryType>& Entries, FGuid Id)
	{
		const EntryType* Entry = FindAttachment(Entries, Id);
		if (!Entry)
		{
			return nullptr;
		}
		UScriptStruct* Type = EntryType::StaticStruct();
		const TSharedRef<FStructOnScope> Details = MakeShared<FStructOnScope>(Type);
		Type->CopyScriptStruct(Details->GetStructMemory(), Entry);
		return Details;
	}

	template <typename EntryType>
	FName MakeAttachmentName(const TArray<EntryType>& Entries, const TCHAR* Prefix, FName EntryType::* NameMember)
	{
		FName Name(Prefix);
		for (int32 Index = 2; Entries.ContainsByPredicate([&](const EntryType& Entry) { return Entry.*NameMember == Name; }); ++Index)
		{
			Name = FName(*FString::Printf(TEXT("%s_%d"), Prefix, Index));
		}
		return Name;
	}
}

TSharedPtr<FStructOnScope> FCharacterEditor::ReadRigAttachmentDetails() const
{
	switch (SelectedAttachmentKind)
	{
	case ECharacterOutlinerAttachment::Socket: return MakeAttachmentDetails(Source->Data.Sockets, SelectedAttachment);
	case ECharacterOutlinerAttachment::IK: return MakeAttachmentDetails(Source->Data.RuntimeIKChains, SelectedAttachment);
	case ECharacterOutlinerAttachment::Collision: return MakeAttachmentDetails(Source->Data.Collision, SelectedAttachment);
	case ECharacterOutlinerAttachment::Pose: return MakeAttachmentDetails(Source->Data.Poses, SelectedAttachment);
	default: return nullptr;
	}
}

FName FCharacterEditor::ReadRigAttachmentName() const
{
	if (!Source)
	{
		return NAME_None;
	}
	const auto ReadName = [this](const auto& Entries, auto NameMember)
	{
		const auto* Entry = FindAttachment(Entries, SelectedAttachment);
		return Entry ? Entry->*NameMember : NAME_None;
	};
	switch (SelectedAttachmentKind)
	{
	case ECharacterOutlinerAttachment::Socket: return ReadName(Source->Data.Sockets, &FVoxelAssetSocket::Name);
	case ECharacterOutlinerAttachment::IK: return ReadName(Source->Data.RuntimeIKChains, &FVoxelAssetIKChain::Goal);
	case ECharacterOutlinerAttachment::Collision: return ReadName(Source->Data.Collision, &FVoxelAssetCollision::Name);
	case ECharacterOutlinerAttachment::Pose: return ReadName(Source->Data.Poses, &FVoxelAssetPose::Name);
	default: return NAME_None;
	}
}

void FCharacterEditor::AddRigAttachment(ECharacterOutlinerAttachment Kind)
{
	if (!Source || !GEditor || GEditor->PlayWorld || Source->Data.Bones.IsEmpty() || Kind == ECharacterOutlinerAttachment::None)
	{
		return;
	}
	const FCharacterSourceBone* Selected = GetSelectedBone();
	const FGuid Bone = Selected ? Selected->Id : Source->Data.Bones[0].Id;
	const FGuid Id = FGuid::NewGuid();
	FCharacterSourceData& Data = Source->Data;
	FVoxelAssetPose Pose;
	if (Kind == ECharacterOutlinerAttachment::Pose)
	{
		const FVoxelAssetPose* Current = Data.Poses.FindByPredicate([this](const FVoxelAssetPose& Entry) { return Entry.Id == UsedPose; });
		if (Current)
		{
			Pose.Tracks = Current->Tracks;
		}
		else
		{
			FString Error;
			if (!AssetRigAttachments::CapturePose(Data, nullptr, 0.0, Pose, Error))
			{
				Status = FText::FromString(Error);
				return;
			}
		}
	}
	const FScopedTransaction Transaction(LOCTEXT("Add", "Add Character Rig Item"));
	Source->Modify();
	switch (Kind)
	{
	case ECharacterOutlinerAttachment::Socket:
	{
		const FName Name = MakeAttachmentName(Data.Sockets, TEXT("Socket"), &FVoxelAssetSocket::Name);
		FVoxelAssetSocket& Socket = Data.Sockets.AddDefaulted_GetRef();
		Socket.Id = Id;
		Socket.Name = Name;
		Socket.Bone = Bone;
		break;
	}
	case ECharacterOutlinerAttachment::IK:
	{
		const FName Name = MakeAttachmentName(Data.RuntimeIKChains, TEXT("IKGoal"), &FVoxelAssetIKChain::Goal);
		FVoxelAssetIKChain& IK = Data.RuntimeIKChains.AddDefaulted_GetRef();
		IK.Id = Id;
		IK.Goal = Name;
		IK.StartBone = Bone;
		IK.EndBone = Bone;
		IK.Solver = EVoxelRuntimeIKSolver::BoneTransform;
		break;
	}
	case ECharacterOutlinerAttachment::Collision:
	{
		const FName Name = MakeAttachmentName(Data.Collision, TEXT("Collision"), &FVoxelAssetCollision::Name);
		FVoxelAssetCollision& Collision = Data.Collision.AddDefaulted_GetRef();
		Collision.Id = Id;
		Collision.Name = Name;
		Collision.Bone = Bone;
		break;
	}
	case ECharacterOutlinerAttachment::Pose:
		Pose.Id = Id;
		Pose.Name = MakeAttachmentName(Data.Poses, TEXT("Pose"), &FVoxelAssetPose::Name);
		Data.Poses.Add(MoveTemp(Pose));
		break;
	default: checkNoEntry(); break;
	}
	Source->MarkPackageDirty();
	RefreshSourcePanels();
	SelectRigAttachment(Kind, Id);
	if (Outliner)
	{
		Outliner->SelectAttachmentInTree(Kind, Id);
	}
}

void FCharacterEditor::RemoveRigAttachment(ECharacterOutlinerAttachment Kind, FGuid Id)
{
	if (!Source || !GEditor || GEditor->PlayWorld || !Id.IsValid() || IsRigAttachmentLocked(Kind, Id))
	{
		return;
	}
	const auto Match = [Id](const auto& Item) { return Item.Id == Id; };
	const FScopedTransaction Transaction(LOCTEXT("Remove", "Remove Character Rig Item"));
	Source->Modify();
	FCharacterSourceData& Data = Source->Data;
	switch (Kind)
	{
	case ECharacterOutlinerAttachment::Socket:
		Data.Sockets.RemoveAll(Match);
		break;
	case ECharacterOutlinerAttachment::IK: Data.RuntimeIKChains.RemoveAll(Match); break;
	case ECharacterOutlinerAttachment::Collision: Data.Collision.RemoveAll(Match); break;
	case ECharacterOutlinerAttachment::Pose: Data.Poses.RemoveAll(Match); break;
	default: return;
	}
	if (UsedPose == Id) ToggleUsedPose(Id);
	if (SelectedAttachment == Id)
	{
		SelectRigAttachment(ECharacterOutlinerAttachment::None, FGuid());
	}
	Source->MarkPackageDirty();
	RefreshSourcePanels();
}

void FCharacterEditor::ApplyRigAttachmentDetails()
{
	if (!Source || !RigAttachmentDetailsData || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor ||
		IsRigAttachmentLocked(SelectedAttachmentKind, SelectedAttachment))
	{
		return;
	}
	if (SelectedAttachmentKind == ECharacterOutlinerAttachment::Socket)
	{
		FVoxelAssetSocket Edited = *reinterpret_cast<const FVoxelAssetSocket*>(RigAttachmentDetailsData->GetStructMemory());
		Edited.Id = SelectedAttachment;
		const bool bWasDirty = Source->GetOutermost()->IsDirty();
		if (AssetRigAttachments::CommitSocketEdit(*Source, Edited, LOCTEXT("EditSocket", "Edit Character Socket")) && !bWasDirty)
		{
			RefreshBuildReferences();
		}
		return;
	}
	const bool bWasDirty = Source->GetOutermost()->IsDirty();
	const auto Commit = [this](auto Member)
	{
		auto& Items = Source->Data.*Member;
		using FItem = typename std::decay_t<decltype(Items)>::ElementType;
		const FItem* Previous = Items.FindByPredicate([this](const FItem& Value) { return Value.Id == SelectedAttachment; });
		if (!Previous || RigAttachmentDetailsData->GetStruct() != FItem::StaticStruct()) return false;
		FItem Edited = *reinterpret_cast<const FItem*>(RigAttachmentDetailsData->GetStructMemory());
		Edited.Id = SelectedAttachment;
		if (FItem::StaticStruct()->CompareScriptStruct(Previous, &Edited, 0)) return false;
		const auto Write = [Member](FItem Value)
		{
			return [Member, Value = MoveTemp(Value)](UCharacterAsset& Asset)
			{
				if (FItem* Item = (Asset.Data.*Member).FindByPredicate([&Value](const FItem& Entry) { return Entry.Id == Value.Id; }))
				{
					*Item = Value;
				}
			};
		};
		CommitObjectEdit(LOCTEXT("Edit", "Edit Character Rig Item"), Write(Edited), Write(*Previous));
		return true;
	};
	bool bChanged = false;
	switch (SelectedAttachmentKind)
	{
	case ECharacterOutlinerAttachment::IK: bChanged = Commit(&FCharacterSourceData::RuntimeIKChains); break;
	case ECharacterOutlinerAttachment::Collision: bChanged = Commit(&FCharacterSourceData::Collision); break;
	case ECharacterOutlinerAttachment::Pose: bChanged = Commit(&FCharacterSourceData::Poses); break;
	default: return;
	}
	if (!bChanged) return;
	if (SelectedAttachmentKind == ECharacterOutlinerAttachment::Pose && UsedPose == SelectedAttachment)
	{
		RefreshUsedPose();
	}
	if (!bWasDirty) RefreshBuildReferences();
}

#undef LOCTEXT_NAMESPACE
