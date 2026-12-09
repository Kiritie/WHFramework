#include "Scene/Object/Asset/ObjectAssetEditorLibrary.h"

#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"
#include "Scene/Object/ObjectEditor.h"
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

DEFINE_LOG_CATEGORY_STATIC(LogObjectAssetEditor, Log, All);

namespace
{
	FObjectEditor* FindOpenObjectEditor(UObjectAsset* Source)
	{
		UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
		IAssetEditorInstance* Instance = Editors ? Editors->FindEditorForAsset(Source, false) : nullptr;
		return Instance && Instance->GetEditorName() == TEXT("ObjectEditor") ? static_cast<FObjectEditor*>(Instance) : nullptr;
	}

	bool ObjectReportFailure(bool bSuccess, const FString& Report)
	{
		if (!bSuccess) UE_LOG(LogObjectAssetEditor, Warning, TEXT("%s"), *Report);
		return bSuccess;
	}
}

bool UObjectAssetEditorLibrary::OpenMeshTool(UObjectAsset* Source, EObjectMeshEditTool Tool, FString& Report)
{
	USkeletalMesh* Mesh = Source ? Source->GetSourceMesh() : nullptr;
	if (!Mesh || !Mesh->GetOutermost()->GetName().StartsWith(Source->GetManagedDirectory() / TEXT("Import/")))
	{
		Report = TEXT("Import an editable object mesh before opening a mesh tool.");
		return false;
	}
	FString Command;
	switch (Tool)
	{
	case EObjectMeshEditTool::VertexColors: Command = TEXT("BeginMeshVertexPaintTool"); break;
	case EObjectMeshEditTool::Skeleton: Command = TEXT("BeginSkeletonEditingTool"); break;
	case EObjectMeshEditTool::SkinWeights: Command = TEXT("BeginSkinWeightsPaintTool"); break;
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

bool UObjectAssetEditorLibrary::ImportObjectFBX(UObjectAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs)
{
	if (!Source)
	{
		Report = TEXT("Select an Object Asset.");
		return false;
	}
	if (!ObjectReportFailure(FObjectAssetEditorService::Import(*Source, Filename, Report, bReplaceEditedInputs), Report))
	{
		return false;
	}
	if (FObjectEditor* Editor = FindOpenObjectEditor(Source))
	{
		Editor->RefreshAfterModelImport(Report);
	}
	return true;
}

bool UObjectAssetEditorLibrary::ImportAnimationFBX(UObjectAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs)
{
	if (!Source)
	{
		Report = TEXT("Select an Object Asset.");
		return false;
	}
	if (!ObjectReportFailure(FObjectAssetEditorService::ImportAnimation(*Source, Filename, Report, bReplaceEditedInputs), Report))
	{
		return false;
	}
	if (FObjectEditor* Editor = FindOpenObjectEditor(Source))
	{
		Editor->RefreshAfterAnimationImport(Filename, Report, false);
	}
	return true;
}

bool UObjectAssetEditorLibrary::BuildObject(UObjectAsset* Source, FString& Report)
{
	if (Source) return ObjectReportFailure(FObjectAssetEditorService::Build(*Source, Report), Report);
	Report = TEXT("Select an Object Asset.");
	return false;
}

bool UObjectAssetEditorLibrary::PlaceSkeleton(UObjectAsset* Source, const TArray<FObjectBonePlacement>& Placements, FString& Report)
{
	if (!Source || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor ||
		Source->Data.Faces.IsEmpty() || !Source->Data.Bones.IsEmpty() || !Source->Data.Animations.IsEmpty())
	{
		Report = TEXT("Open an object with applied geometry and no existing skeleton in the editor.");
		return ObjectReportFailure(false, Report);
	}
	if (Placements.IsEmpty())
	{
		Report = TEXT("Provide the root and its descendant bones.");
		return ObjectReportFailure(false, Report);
	}

	TSet<FName> Names;
	TArray<FCharacterSourceBone> Bones;
	Bones.Reserve(Placements.Num());
	for (const FObjectBonePlacement& Placement : Placements)
	{
		const bool bValidParent = Bones.IsEmpty() ? Placement.Parent == INDEX_NONE : Bones.IsValidIndex(Placement.Parent);
		if (!bValidParent || Placement.Name.IsNone() || Names.Contains(Placement.Name) ||
			!Placement.LocalTransform.IsValid() || Placement.LocalTransform.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER)
		{
			Report = FString::Printf(TEXT("Bone '%s' needs a unique name, a preceding parent and a valid local transform."), *Placement.Name.ToString());
			return ObjectReportFailure(false, Report);
		}
		Names.Add(Placement.Name);
		FCharacterSourceBone& Bone = Bones.AddDefaulted_GetRef();
		Bone.Id = FGuid::NewGuid();
		Bone.Name = Placement.Name;
		Bone.Parent = Placement.Parent;
		Bone.LocalTransform = Placement.LocalTransform;
	}

	const FScopedTransaction Transaction(NSLOCTEXT("ObjectEditor", "PlaceSkeleton", "Place Object Skeleton"));
	Source->Modify();
	Source->Data.Bones = MoveTemp(Bones);
	Source->MarkPackageDirty();
	Report = FString::Printf(TEXT("Placed %d bones."), Placements.Num());
	return true;
}
