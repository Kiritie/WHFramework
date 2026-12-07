#pragma once

#include "CoreMinimal.h"
#include "Character/Asset/CharacterAsset.h"

class USkeletalMesh;
class UStaticMesh;
struct FAnimationAuthoringBone;
struct FAssetCreationSourceState;

struct FCharacterPreparedImport
{
	FCharacterSourceData Data;
	TArray<FCharacterAnimationFile> AnimationFiles;
	FString File;
	FString Hash;
	FString Warnings;
};

class WHFRAMEWORKEDITOR_API FCharacterAssetEditorService
{
public:
	static bool Import(UCharacterAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs = false,
		bool* OutRequiresRigReplacementConfirmation = nullptr);
	static bool PrepareImport(const UCharacterAsset& Source, const FString& Filename, FCharacterPreparedImport& Prepared,
		FString& Error, bool bReplaceEditedInputs = false, bool* OutRequiresRigReplacementConfirmation = nullptr);
	static bool ApplyImport(UCharacterAsset& Source, FCharacterPreparedImport&& Prepared, FString& Error);
	static bool HasLocalEdits(const UCharacterAsset& Source);
	static bool ImportAnimation(UCharacterAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs = false);
	static bool Build(UCharacterAsset& Source, FString& Error);
	static bool CleanupRetired(UCharacterAsset& Source, FString& OutWarning);
	static bool ValidateAuthoringData(UCharacterAsset& Source, FString& Error);
	static USkeletalMesh* CreatePreviewMesh(UCharacterAsset& Source, FString& Error, bool bVisiblePartsOnly = false,
		TMap<FName, int32>* OutPreviewPartsBySlot = nullptr);
	static UStaticMesh* CreatePreviewStaticMesh(UCharacterAsset& Source, FString& Error, bool bVisiblePartsOnly = false,
		int32 SoloPart = INDEX_NONE, const UStaticMesh* MaterialSource = nullptr);
	static void GetAuthoringBones(const UCharacterAsset& Source, TArray<FAnimationAuthoringBone>& Bones);
	static bool ValidateSource(UObject& Source, FAssetCreationSourceState& State, FString& Error);
	static FString Fingerprint(const UCharacterAsset& Source);
};
