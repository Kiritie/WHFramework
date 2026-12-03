#include "Character/CharacterEditor.h"

#include "Async/Async.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterRigAttachments.h"
#include "Character/Outliner/SCharacterOutliner.h"
#include "Editor.h"
#include "ScopedTransaction.h"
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
	bool UpdateAttachment(TArray<EntryType>& Entries, FGuid Id, const FStructOnScope& Details)
	{
		const int32 Index = Entries.IndexOfByPredicate([Id](const EntryType& Entry) { return Entry.Id == Id; });
		if (Index == INDEX_NONE || Details.GetStruct() != EntryType::StaticStruct())
		{
			return false;
		}
		EntryType::StaticStruct()->CopyScriptStruct(&Entries[Index], Details.GetStructMemory());
		Entries[Index].Id = Id;
		return true;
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
		FString Error;
		if (!CharacterRigAttachments::CapturePose(Data, GetActiveAnimation(), GetAnimationFrame(), Pose, Error))
		{
			Status = FText::FromString(Error);
			return;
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
	case ECharacterOutlinerAttachment::Socket: Data.Sockets.RemoveAll(Match); break;
	case ECharacterOutlinerAttachment::IK: Data.RuntimeIKChains.RemoveAll(Match); break;
	case ECharacterOutlinerAttachment::Collision: Data.Collision.RemoveAll(Match); break;
	case ECharacterOutlinerAttachment::Pose: Data.Poses.RemoveAll(Match); break;
	default: return;
	}
	if (SelectedAttachment == Id)
	{
		SelectRigAttachment(ECharacterOutlinerAttachment::None, FGuid());
	}
	Source->MarkPackageDirty();
	RefreshSourcePanels();
}

void FCharacterEditor::ApplyRigAttachmentDetails()
{
	if (!Source || !RigAttachmentDetailsData || !GEditor || GEditor->PlayWorld ||
		IsRigAttachmentLocked(SelectedAttachmentKind, SelectedAttachment))
	{
		return;
	}
	FCharacterSourceData& Data = Source->Data;
	const FScopedTransaction Transaction(LOCTEXT("Edit", "Edit Character Rig Item"));
	Source->Modify();
	switch (SelectedAttachmentKind)
	{
	case ECharacterOutlinerAttachment::Socket: UpdateAttachment(Data.Sockets, SelectedAttachment, *RigAttachmentDetailsData); break;
	case ECharacterOutlinerAttachment::IK: UpdateAttachment(Data.RuntimeIKChains, SelectedAttachment, *RigAttachmentDetailsData); break;
	case ECharacterOutlinerAttachment::Collision: UpdateAttachment(Data.Collision, SelectedAttachment, *RigAttachmentDetailsData); break;
	case ECharacterOutlinerAttachment::Pose: UpdateAttachment(Data.Poses, SelectedAttachment, *RigAttachmentDetailsData); break;
	default: return;
	}
	Source->MarkPackageDirty();
	AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FCharacterEditor>(SharedThis(this))]
	{
		if (const TSharedPtr<FCharacterEditor> Editor = Weak.Pin())
		{
			Editor->RefreshSourcePanels();
			Editor->PreviewSelectedPose();
		}
	});
}

#undef LOCTEXT_NAMESPACE
