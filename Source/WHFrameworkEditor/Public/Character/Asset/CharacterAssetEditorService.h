#pragma once

#include "CoreMinimal.h"

class UCharacterAsset;
class USkeletalMesh;
class UStaticMesh;
struct FAnimationAuthoringBone;
struct FAssetCreationSourceState;

class WHFRAMEWORKEDITOR_API FCharacterAssetEditorService
{
public:
	static bool Import(UCharacterAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs = false,
		bool* OutRequiresRigReplacementConfirmation = nullptr);
	static bool HasLocalEdits(const UCharacterAsset& Source);
	static bool ImportAnimation(UCharacterAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs = false);
	static bool Build(UCharacterAsset& Source, FString& Error);
	static bool ValidateAuthoringData(UCharacterAsset& Source, FString& Error);
	static USkeletalMesh* CreatePreviewMesh(UCharacterAsset& Source, FString& Error, bool bVisiblePartsOnly = false,
		TMap<FName, int32>* OutPreviewPartsBySlot = nullptr);
	static UStaticMesh* CreatePreviewStaticMesh(UCharacterAsset& Source, FString& Error, bool bVisiblePartsOnly = false,
		int32 SoloPart = INDEX_NONE, const UStaticMesh* MaterialSource = nullptr);
	static void GetAuthoringBones(const UCharacterAsset& Source, TArray<FAnimationAuthoringBone>& Bones);
	static bool ValidateSource(UObject& Source, FAssetCreationSourceState& State, FString& Error);
	static FString Fingerprint(const UCharacterAsset& Source);
};
