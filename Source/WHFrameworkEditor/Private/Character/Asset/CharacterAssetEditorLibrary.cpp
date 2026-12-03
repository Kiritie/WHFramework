#include "Character/Asset/CharacterAssetEditorLibrary.h"

#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterAssetEditorService.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Tools/EdModeInteractiveToolsContext.h"
#include "Tools/UEdMode.h"

DEFINE_LOG_CATEGORY_STATIC(LogCharacterAssetEditor, Log, All);

namespace
{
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
	if (Source) return ReportFailure(FCharacterAssetEditorService::Import(*Source, Filename, Report, bReplaceEditedInputs), Report);
	Report = TEXT("Select a Character Asset.");
	return false;
}

bool UCharacterAssetEditorLibrary::ImportAnimationFBX(UCharacterAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs)
{
	if (Source) return ReportFailure(FCharacterAssetEditorService::ImportAnimation(*Source, Filename, Report, bReplaceEditedInputs), Report);
	Report = TEXT("Select a Character Asset.");
	return false;
}

bool UCharacterAssetEditorLibrary::BuildCharacter(UCharacterAsset* Source, FString& Report)
{
	if (Source) return ReportFailure(FCharacterAssetEditorService::Build(*Source, Report), Report);
	Report = TEXT("Select a Character Asset.");
	return false;
}
