#include "Scene/Object/ObjectEditor.h"

#include <type_traits>

#include "Async/Async.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Scene/Object/Outliner/SObjectOutliner.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"

#define LOCTEXT_NAMESPACE "ObjectEditorAttachments"

namespace
{
	template <typename EntryType>
	const EntryType* ObjectFindAttachment(const TArray<EntryType>& Entries, FGuid Id)
	{
		return Entries.FindByPredicate([Id](const EntryType& Entry) { return Entry.Id == Id; });
	}

	template <typename EntryType>
	TSharedPtr<FStructOnScope> ObjectMakeAttachmentDetails(const TArray<EntryType>& Entries, FGuid Id)
	{
		const EntryType* Entry = ObjectFindAttachment(Entries, Id);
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
	FName ObjectMakeAttachmentName(const TArray<EntryType>& Entries, const TCHAR* Prefix, FName EntryType::* NameMember)
	{
		FName Name(Prefix);
		for (int32 Index = 2; Entries.ContainsByPredicate([&](const EntryType& Entry) { return Entry.*NameMember == Name; }); ++Index)
		{
			Name = FName(*FString::Printf(TEXT("%s_%d"), Prefix, Index));
		}
		return Name;
	}
}

TSharedPtr<FStructOnScope> FObjectEditor::ReadRigAttachmentDetails() const
{
	switch (SelectedAttachmentKind)
	{
	case EObjectOutlinerAttachment::Socket: return ObjectMakeAttachmentDetails(Source->Data.Sockets, SelectedAttachment);
	case EObjectOutlinerAttachment::IK: return ObjectMakeAttachmentDetails(Source->Data.RuntimeIKChains, SelectedAttachment);
	case EObjectOutlinerAttachment::Collision: return ObjectMakeAttachmentDetails(Source->Data.Collision, SelectedAttachment);
	case EObjectOutlinerAttachment::Pose: return ObjectMakeAttachmentDetails(Source->Data.Poses, SelectedAttachment);
	default: return nullptr;
	}
}

FName FObjectEditor::ReadRigAttachmentName() const
{
	if (!Source)
	{
		return NAME_None;
	}
	const auto ReadName = [this](const auto& Entries, auto NameMember)
	{
		const auto* Entry = ObjectFindAttachment(Entries, SelectedAttachment);
		return Entry ? Entry->*NameMember : NAME_None;
	};
	switch (SelectedAttachmentKind)
	{
	case EObjectOutlinerAttachment::Socket: return ReadName(Source->Data.Sockets, &FVoxelAssetSocket::Name);
	case EObjectOutlinerAttachment::IK: return ReadName(Source->Data.RuntimeIKChains, &FVoxelAssetIKChain::Goal);
	case EObjectOutlinerAttachment::Collision: return ReadName(Source->Data.Collision, &FVoxelAssetCollision::Name);
	case EObjectOutlinerAttachment::Pose: return ReadName(Source->Data.Poses, &FVoxelAssetPose::Name);
	default: return NAME_None;
	}
}

void FObjectEditor::AddRigAttachment(EObjectOutlinerAttachment Kind)
{
	if (!Source || !GEditor || GEditor->PlayWorld || Source->Data.Bones.IsEmpty() || Kind == EObjectOutlinerAttachment::None)
	{
		return;
	}
	const FCharacterSourceBone* Selected = GetSelectedBone();
	const FGuid Bone = Selected ? Selected->Id : Source->Data.Bones[0].Id;
	const FGuid Id = FGuid::NewGuid();
	FCharacterSourceData& Data = Source->Data;
	FVoxelAssetPose Pose;
	if (Kind == EObjectOutlinerAttachment::Pose)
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
	const FScopedTransaction Transaction(LOCTEXT("Add", "Add Object Rig Item"));
	Source->Modify();
	switch (Kind)
	{
	case EObjectOutlinerAttachment::Socket:
	{
		const FName Name = ObjectMakeAttachmentName(Data.Sockets, TEXT("Socket"), &FVoxelAssetSocket::Name);
		FVoxelAssetSocket& Socket = Data.Sockets.AddDefaulted_GetRef();
		Socket.Id = Id;
		Socket.Name = Name;
		Socket.Bone = Bone;
		break;
	}
	case EObjectOutlinerAttachment::IK:
	{
		const FName Name = ObjectMakeAttachmentName(Data.RuntimeIKChains, TEXT("IKGoal"), &FVoxelAssetIKChain::Goal);
		FVoxelAssetIKChain& IK = Data.RuntimeIKChains.AddDefaulted_GetRef();
		IK.Id = Id;
		IK.Goal = Name;
		IK.StartBone = Bone;
		IK.EndBone = Bone;
		IK.Solver = EVoxelRuntimeIKSolver::BoneTransform;
		break;
	}
	case EObjectOutlinerAttachment::Collision:
	{
		const FName Name = ObjectMakeAttachmentName(Data.Collision, TEXT("Collision"), &FVoxelAssetCollision::Name);
		FVoxelAssetCollision& Collision = Data.Collision.AddDefaulted_GetRef();
		Collision.Id = Id;
		Collision.Name = Name;
		Collision.Bone = Bone;
		break;
	}
	case EObjectOutlinerAttachment::Pose:
		Pose.Id = Id;
		Pose.Name = ObjectMakeAttachmentName(Data.Poses, TEXT("Pose"), &FVoxelAssetPose::Name);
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

void FObjectEditor::RemoveRigAttachment(EObjectOutlinerAttachment Kind, FGuid Id)
{
	if (!Source || !GEditor || GEditor->PlayWorld || !Id.IsValid() || IsRigAttachmentLocked(Kind, Id))
	{
		return;
	}
	const auto Match = [Id](const auto& Item) { return Item.Id == Id; };
	const FScopedTransaction Transaction(LOCTEXT("Remove", "Remove Object Rig Item"));
	Source->Modify();
	FCharacterSourceData& Data = Source->Data;
	switch (Kind)
	{
	case EObjectOutlinerAttachment::Socket:
		Data.Sockets.RemoveAll(Match);
		break;
	case EObjectOutlinerAttachment::IK: Data.RuntimeIKChains.RemoveAll(Match); break;
	case EObjectOutlinerAttachment::Collision: Data.Collision.RemoveAll(Match); break;
	case EObjectOutlinerAttachment::Pose: Data.Poses.RemoveAll(Match); break;
	default: return;
	}
	if (UsedPose == Id) ToggleUsedPose(Id);
	if (SelectedAttachment == Id)
	{
		SelectRigAttachment(EObjectOutlinerAttachment::None, FGuid());
	}
	Source->MarkPackageDirty();
	RefreshSourcePanels();
}

void FObjectEditor::ApplyRigAttachmentDetails()
{
	if (!Source || !RigAttachmentDetailsData || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor ||
		IsRigAttachmentLocked(SelectedAttachmentKind, SelectedAttachment))
	{
		return;
	}
	if (SelectedAttachmentKind == EObjectOutlinerAttachment::Socket)
	{
		FVoxelAssetSocket Edited = *reinterpret_cast<const FVoxelAssetSocket*>(RigAttachmentDetailsData->GetStructMemory());
		Edited.Id = SelectedAttachment;
		const bool bWasDirty = Source->GetOutermost()->IsDirty();
		if (AssetRigAttachments::CommitSocketEdit(*Source, Edited, LOCTEXT("EditSocket", "Edit Object Socket")) && !bWasDirty)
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
			return [Member, Value = MoveTemp(Value)](UObjectAsset& Asset)
			{
				if (FItem* Item = (Asset.Data.*Member).FindByPredicate([&Value](const FItem& Entry) { return Entry.Id == Value.Id; }))
				{
					*Item = Value;
				}
			};
		};
		CommitObjectEdit(LOCTEXT("Edit", "Edit Object Rig Item"), Write(Edited), Write(*Previous));
		return true;
	};
	bool bChanged = false;
	switch (SelectedAttachmentKind)
	{
	case EObjectOutlinerAttachment::IK: bChanged = Commit(&FCharacterSourceData::RuntimeIKChains); break;
	case EObjectOutlinerAttachment::Collision: bChanged = Commit(&FCharacterSourceData::Collision); break;
	case EObjectOutlinerAttachment::Pose: bChanged = Commit(&FCharacterSourceData::Poses); break;
	default: return;
	}
	if (!bChanged) return;
	if (SelectedAttachmentKind == EObjectOutlinerAttachment::Pose && UsedPose == SelectedAttachment)
	{
		RefreshUsedPose();
	}
	if (!bWasDirty) RefreshBuildReferences();
}

#undef LOCTEXT_NAMESPACE
