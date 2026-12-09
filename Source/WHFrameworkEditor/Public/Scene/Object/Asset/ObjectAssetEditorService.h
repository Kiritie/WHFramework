#pragma once

#include "CoreMinimal.h"
#include "Scene/Object/Asset/ObjectAsset.h"

class USkeletalMesh;
class UStaticMesh;
struct FAnimationAuthoringBone;
struct FAssetCreationSourceState;
struct FAssetMeshLODSettings;

struct FObjectPreparedImport
{
	FCharacterSourceData Data;
	TArray<FObjectAnimationFile> AnimationFiles;
	FString File;
	FString Hash;
	FString Warnings;
};

class WHFRAMEWORKEDITOR_API FObjectAssetEditorService
{
public:
	static bool Import(UObjectAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs = false,
		bool* OutRequiresRigReplacementConfirmation = nullptr);
	static bool PrepareImport(const UObjectAsset& Source, const FString& Filename, FObjectPreparedImport& Prepared,
		FString& Error, bool bReplaceEditedInputs = false, bool* OutRequiresRigReplacementConfirmation = nullptr);
	static bool ApplyImport(UObjectAsset& Source, FObjectPreparedImport&& Prepared, FString& Error);
	static bool HasLocalEdits(const UObjectAsset& Source);
	static bool ImportAnimation(UObjectAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs = false);
	static bool Build(UObjectAsset& Source, FString& Error);
	static bool CleanupBuildOutputs(UObjectAsset& Source, FString& OutWarning);
	static bool ValidateAuthoringData(UObjectAsset& Source, FString& Error);
	static USkeletalMesh* CreatePreviewMesh(UObjectAsset& Source, FString& Error, bool bVisiblePartsOnly = false,
		TMap<FName, int32>* OutPreviewPartsBySlot = nullptr, TMap<FName, int32>* OutPreviewMaterialsBySlot = nullptr);
	static UStaticMesh* CreatePreviewStaticMesh(UObjectAsset& Source, FString& Error, bool bVisiblePartsOnly = false,
		int32 SoloPart = INDEX_NONE, const UStaticMesh* MaterialSource = nullptr);
	static UStaticMesh* CreateDraftStaticMesh(const UObjectAsset& Source, const UStaticMesh& Preview, const FAssetMeshLODSettings& LOD,
		FString& Error);
	static void GetAuthoringBones(const UObjectAsset& Source, TArray<FAnimationAuthoringBone>& Bones);
	static void RegisterPublicationTemplate();
	static bool ValidateSource(UObject& Source, FAssetCreationSourceState& State, FString& Error);
	static FString Fingerprint(const UObjectAsset& Source);
};
