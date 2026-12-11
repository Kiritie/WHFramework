#include "Asset/AssetSourceEditorToolset.h"
#include "Character/Asset/CharacterAssetEditorLibrary.h"

#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterTemplate.h"
#include "Character/Asset/CharacterAssetEditorService.h"
#include "Character/CharacterEditor.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Tools/EdModeInteractiveToolsContext.h"
#include "Tools/UEdMode.h"

DEFINE_LOG_CATEGORY_STATIC(LogCharacterAssetEditor, Log, All);

namespace
{
	FCharacterEditor* FindOpenCharacterEditor(UCharacterAsset* Source)
	{
		UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
		IAssetEditorInstance* Instance = Editors ? Editors->FindEditorForAsset(Source, false) : nullptr;
		return Instance && Instance->GetEditorName() == TEXT("CharacterEditor") ? static_cast<FCharacterEditor*>(Instance) : nullptr;
	}

	bool ReportFailure(bool bSuccess, const FString& Report)
	{
		if (!bSuccess) UE_LOG(LogCharacterAssetEditor, Warning, TEXT("%s"), *Report);
		return bSuccess;
	}
}

bool UCharacterAssetEditorLibrary::OpenMeshTool(UCharacterAsset* Source, ECharacterMeshEditTool Tool, FString& Report)
{
	USkeletalMesh* Mesh = Source ? Source->GetSourceMesh() : nullptr;
	if (!Mesh || !Mesh->GetOutermost()->GetName().StartsWith(Source->GetManagedDirectory() / TEXT("Import/")))
	{
		Report = TEXT("Import an editable character mesh before opening a mesh tool.");
		return false;
	}
	FString Command;
	switch (Tool)
	{
	case ECharacterMeshEditTool::VertexColors: Command = TEXT("BeginMeshVertexPaintTool"); break;
	case ECharacterMeshEditTool::Skeleton: Command = TEXT("BeginSkeletonEditingTool"); break;
	case ECharacterMeshEditTool::SkinWeights: Command = TEXT("BeginSkinWeightsPaintTool"); break;
	default:
		Report = TEXT("Select a vertex color, skeleton or skin weight tool.");
		return false;
	}
	UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!Editors->OpenEditorForAsset(Mesh)) return false;
	IAssetEditorInstance* Instance = Editors->FindEditorForAsset(Mesh, true);
	if (!Instance || Instance->GetEditorName() != TEXT("SkeletalMeshEditor"))
	{
		Report = TEXT("Could not open the native skeletal mesh editor.");
		return false;
	}
	FAssetEditorToolkit* Toolkit = static_cast<FAssetEditorToolkit*>(Instance);
	FEditorModeTools& Modes = Toolkit->GetEditorModeManager();
	const FName ModeId(TEXT("SkeletalMeshModelingToolsEditorMode"));
	if (!Modes.IsModeActive(ModeId))
	{
		const auto Toggle = FInputBindingManager::Get().FindCommandInContext(TEXT("SkeletalMeshModelingTools"), TEXT("ToggleEditingToolsMode"));
		if (Toggle.IsValid()) Toolkit->GetToolkitCommands()->TryExecuteAction(Toggle.ToSharedRef());
	}
	UEdMode* Mode = Modes.GetActiveScriptableMode(ModeId);
	UEditorInteractiveToolsContext* Context = Mode ? Mode->GetInteractiveToolsContext() : nullptr;
	if (Context && Context->HasActiveTool() && Context->GetActiveToolName() == Command)
	{
		Report = Context->GetActiveToolName();
		return true;
	}
	if (!Context || Context->HasActiveTool() || !Context->CanStartTool(Command))
	{
		Report = TEXT("Finish the active tool or enable Skeletal Mesh Editing Tools for this mesh.");
		return false;
	}
	Context->StartTool(Command);
	Report = FString::Printf(TEXT("Opening %s"), *Command);
	return true;
}

bool UCharacterAssetEditorLibrary::ImportCharacterFBX(UCharacterAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs)
{
	if (!Source)
	{
		Report = TEXT("Select a Character Asset.");
		return false;
	}
	if (!ReportFailure(FCharacterAssetEditorService::Import(*Source, Filename, Report, bReplaceEditedInputs), Report))
	{
		return false;
	}
	if (FCharacterEditor* Editor = FindOpenCharacterEditor(Source))
	{
		Editor->RefreshAfterModelImport(Report);
	}
	return true;
}

FString UAssetSourceEditorToolset::RelinkCharacterAnimationFiles(const FString& SourcePath, const TArray<FString>& NewFiles, bool bApply)
{
	UCharacterAsset* Source = Cast<UCharacterAsset>(FSoftObjectPath(SourcePath).TryLoad());
	if (!Source || Source->GetPathName() != SourcePath) return TEXT("Error: specify the exact Character source object path.");
	FString Report;
	if (!FCharacterAssetEditorService::RelinkAnimationFiles(*Source, NewFiles, bApply, Report)) return TEXT("Error: ") + Report;
	if (bApply)
	{
		if (FCharacterEditor* Editor = FindOpenCharacterEditor(Source))
			Editor->RefreshAfterAnimationImport(NewFiles[0], Report, false);
	}
	return Report;
}

bool UCharacterAssetEditorLibrary::ImportAnimationFBX(UCharacterAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs)
{
	if (!Source)
	{
		Report = TEXT("Select a Character Asset.");
		return false;
	}
	if (!ReportFailure(FCharacterAssetEditorService::ImportAnimation(*Source, Filename, Report, bReplaceEditedInputs), Report))
	{
		return false;
	}
	if (FCharacterEditor* Editor = FindOpenCharacterEditor(Source))
	{
		Editor->RefreshAfterAnimationImport(Filename, Report, false);
	}
	return true;
}

bool UCharacterAssetEditorLibrary::BuildCharacter(UCharacterAsset* Source, FString& Report)
{
	if (Source) return ReportFailure(FCharacterAssetEditorService::Build(*Source, Report), Report);
	Report = TEXT("Select a Character Asset.");
	return false;
}

bool UCharacterAssetEditorLibrary::SynchronizeTemplateSockets(UCharacterTemplate* Destination, const UCharacterAsset* Source, FString& Report)
{
	if (!Source || !Destination || Source == Destination || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		Report = TEXT("Select a character and a character template outside PIE.");
		return ReportFailure(false, Report);
	}
	auto BoneRotation = [](const TArray<FCharacterSourceBone>& Bones, int32 Index)
	{
		FQuat Rotation = FQuat::Identity;
		for (int32 Count = 0; Bones.IsValidIndex(Index) && Count < Bones.Num(); ++Count)
		{
			Rotation = Bones[Index].LocalTransform.GetRotation() * Rotation;
			Index = Bones[Index].Parent;
		}
		return Rotation.GetNormalized();
	};
	const TArray<FCharacterSourceBone>& Bones = Destination->Data.Bones;
	TArray<FVoxelAssetSocket> Sockets;
	Sockets.Reserve(Source->Data.Sockets.Num());
	for (const FVoxelAssetSocket& Original : Source->Data.Sockets)
	{
		const int32 From = Source->Data.Bones.IndexOfByPredicate([&Original](const FCharacterSourceBone& Bone) { return Bone.Id == Original.Bone; });
		const int32 To = From == INDEX_NONE ? INDEX_NONE : Bones.IndexOfByPredicate([&](const FCharacterSourceBone& Bone) { return Bone.Name == Source->Data.Bones[From].Name; });
		if (To == INDEX_NONE)
		{
			Report = TEXT("The destination is missing a bone for socket ") + Original.Name.ToString();
			return ReportFailure(false, Report);
		}
		FVoxelAssetSocket Copy = Original;
		const FQuat Rotation = BoneRotation(Bones, To).Inverse() * BoneRotation(Source->Data.Bones, From);
		Copy.LocalTransform.SetTranslation(Rotation.RotateVector(Original.LocalTransform.GetTranslation()));
		Copy.LocalTransform.SetRotation((Rotation * Original.LocalTransform.GetRotation()).GetNormalized());
		const FVoxelAssetSocket* Existing = Destination->Data.Sockets.FindByPredicate([&Original](const FVoxelAssetSocket& Entry) { return Entry.Name == Original.Name; });
		Copy.Id = Existing && Existing->Id.IsValid() ? Existing->Id : FGuid::NewGuid();
		Copy.PreviewAsset = Existing ? Existing->PreviewAsset : TSoftObjectPtr<UAssetBase>();
		Copy.PreviewSocket = Existing ? Existing->PreviewSocket : NAME_None;
		Copy.Bone = Bones[To].Id;
		Copy.Part.Invalidate();
		Copy.bLocked = false;
		Sockets.Add(Copy);
	}
	const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "SynchronizeTemplateSockets", "Synchronize Character Template Sockets"));
	Destination->Modify();
	Destination->Data.Sockets = MoveTemp(Sockets);
	Destination->MarkPackageDirty();
	Report = FString::Printf(TEXT("Synchronized %d source sockets."), Destination->Data.Sockets.Num());
	return true;
}

bool UCharacterAssetEditorLibrary::CopySourceRuntimeIK(UCharacterAsset* Source, const UCharacterAsset* Template, FString& Report)
{
	if (!Source || !Template || Source == Template || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor ||
		!Source->Data.RuntimeIKChains.IsEmpty() || Template->Data.RuntimeIKChains.IsEmpty())
	{
		Report = TEXT("Select a character without runtime IK and a character with authored runtime IK outside PIE.");
		return ReportFailure(false, Report);
	}
	TArray<FVoxelAssetIKChain> Chains;
	for (const FVoxelAssetIKChain& Original : Template->Data.RuntimeIKChains)
	{
		FVoxelAssetIKChain Copy = Original;
		for (FGuid* Id : {&Copy.StartBone, &Copy.EndBone})
		{
			if (Id == &Copy.StartBone && Copy.Solver == EVoxelRuntimeIKSolver::BoneTransform && !Id->IsValid()) continue;
			const FCharacterSourceBone* From = Template->Data.Bones.FindByPredicate([Id](const FCharacterSourceBone& Bone) { return Bone.Id == *Id; });
			const FCharacterSourceBone* To = From ? Source->Data.Bones.FindByPredicate([From](const FCharacterSourceBone& Bone) { return Bone.Name == From->Name; }) : nullptr;
			if (!To)
			{
				Report = FString::Printf(TEXT("The destination is missing a bone for IK goal %s."), *Original.Goal.ToString());
				return ReportFailure(false, Report);
			}
			*Id = To->Id;
		}
		Copy.Id = FGuid::NewGuid();
		Copy.bLocked = false;
		Chains.Add(Copy);
	}
	const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "CopySourceRuntimeIK", "Copy Character Runtime IK"));
	Source->Modify();
	Source->Data.RuntimeIKChains = MoveTemp(Chains);
	Source->MarkPackageDirty();
	Report = FString::Printf(TEXT("Copied %d runtime IK goals by bone name."), Source->Data.RuntimeIKChains.Num());
	return true;
}

bool UCharacterAssetEditorLibrary::SetSourceSocket(UCharacterAsset* Source, FName SocketName, FName BoneName,
	const FTransform& LocalTransform, FString& Report, FName PreviousSocketName)
{
	if (!Source || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor || SocketName.IsNone() ||
		BoneName.IsNone() || !LocalTransform.IsValid() || LocalTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER)
	{
		Report = TEXT("Select a character, socket, bone and valid socket transform outside PIE.");
		return ReportFailure(false, Report);
	}
	const FCharacterSourceBone* Bone = Source->Data.Bones.FindByPredicate([BoneName](const FCharacterSourceBone& Entry)
	{
		return Entry.Name == BoneName;
	});
	if (!Bone)
	{
		Report = TEXT("The selected bone is not present in the character source: ") + BoneName.ToString();
		return ReportFailure(false, Report);
	}
	const FName LookupName = PreviousSocketName.IsNone() ? SocketName : PreviousSocketName;
	FVoxelAssetSocket* Existing = Source->Data.Sockets.FindByPredicate([LookupName](const FVoxelAssetSocket& Entry)
	{
		return Entry.Name == LookupName;
	});
	if (LookupName != SocketName && (!Existing || Source->Data.Sockets.ContainsByPredicate([SocketName](const FVoxelAssetSocket& Entry) { return Entry.Name == SocketName; })))
	{
		Report = TEXT("Socket renaming requires an existing socket and an unused new name.");
		return ReportFailure(false, Report);
	}
	if (Existing && Existing->bLocked)
	{
		Report = TEXT("The source socket is locked: ") + SocketName.ToString();
		return ReportFailure(false, Report);
	}
	if (Existing && Existing->Id.IsValid() && Existing->Name == SocketName)
	{
		FVoxelAssetSocket Edited = *Existing;
		Edited.Bone = Bone->Id;
		Edited.Part.Invalidate();
		Edited.LocalTransform = LocalTransform;
		AssetRigAttachments::CommitSocketEdit(*Source, Edited, NSLOCTEXT("CharacterEditor", "SetSourceSocket", "Set Character Source Socket"));
		Report = FString::Printf(TEXT("Configured source socket %s on %s."), *SocketName.ToString(), *BoneName.ToString());
		return true;
	}
	const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "SetSourceSocket", "Set Character Source Socket"));
	Source->Modify();
	FVoxelAssetSocket& Socket = Existing ? *Existing : Source->Data.Sockets.AddDefaulted_GetRef();
	if (!Socket.Id.IsValid()) Socket.Id = FGuid::NewGuid();
	Socket.Name = SocketName;
	Socket.Bone = Bone->Id;
	Socket.Part.Invalidate();
	Socket.LocalTransform = LocalTransform;
	Source->MarkPackageDirty();
	Report = FString::Printf(TEXT("Configured source socket %s on %s."), *SocketName.ToString(), *BoneName.ToString());
	return true;
}

void UCharacterAssetEditorLibrary::GetSourceSocketLayout(const UCharacterAsset* Source, TArray<FName>& Bones,
	TArray<FCharacterSourceSocketInfo>& Sockets)
{
	Bones.Reset();
	Sockets.Reset();
	if (!Source) return;
	TMap<FGuid, FName> BoneNames;
	for (const FCharacterSourceBone& Bone : Source->Data.Bones)
	{
		Bones.Add(Bone.Name);
		BoneNames.Add(Bone.Id, Bone.Name);
	}
	for (const FVoxelAssetSocket& Socket : Source->Data.Sockets)
	{
		FCharacterSourceSocketInfo& Info = Sockets.AddDefaulted_GetRef();
		Info.Name = Socket.Name;
		Info.Bone = BoneNames.FindRef(Socket.Bone);
		Info.LocalTransform = Socket.LocalTransform;
	}
}

bool UCharacterAssetEditorLibrary::PlaceSkeleton(UCharacterAsset* Source, const TArray<FCharacterBonePlacement>& Placements, FString& Report)
{
	if (!Source || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor ||
		Source->Data.Faces.IsEmpty() || !Source->Data.Bones.IsEmpty() || !Source->Data.Animations.IsEmpty())
	{
		Report = TEXT("Open a character with applied geometry and no existing skeleton in the editor.");
		return ReportFailure(false, Report);
	}
	if (Placements.IsEmpty())
	{
		Report = TEXT("Provide the root and its descendant bones.");
		return ReportFailure(false, Report);
	}

	TSet<FName> Names;
	TArray<FCharacterSourceBone> Bones;
	Bones.Reserve(Placements.Num());
	for (const FCharacterBonePlacement& Placement : Placements)
	{
		const bool bValidParent = Bones.IsEmpty() ? Placement.Parent == INDEX_NONE : Bones.IsValidIndex(Placement.Parent);
		if (!bValidParent || Placement.Name.IsNone() || Names.Contains(Placement.Name) ||
			!Placement.LocalTransform.IsValid() || Placement.LocalTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER)
		{
			Report = FString::Printf(TEXT("Bone '%s' needs a unique name, a preceding parent and a valid local transform."), *Placement.Name.ToString());
			return ReportFailure(false, Report);
		}
		Names.Add(Placement.Name);
		FCharacterSourceBone& Bone = Bones.AddDefaulted_GetRef();
		Bone.Id = FGuid::NewGuid();
		Bone.Name = Placement.Name;
		Bone.Parent = Placement.Parent;
		Bone.LocalTransform = Placement.LocalTransform;
	}

	const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "PlaceSkeleton", "Place Character Skeleton"));
	Source->Modify();
	Source->Data.Bones = MoveTemp(Bones);
	Source->MarkPackageDirty();
	Report = FString::Printf(TEXT("Placed %d bones."), Placements.Num());
	return true;
}
