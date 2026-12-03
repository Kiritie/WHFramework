#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "CharacterAssetEditorLibrary.generated.h"

class UCharacterAsset;

UENUM(BlueprintType)
enum class ECharacterMeshEditTool : uint8
{
	None,
	VertexColors,
	Skeleton,
	SkinWeights
};

/** Scripting entry points shared with the actions in the character editor. */
UCLASS()
class UCharacterAssetEditorLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool OpenMeshTool(UCharacterAsset* Source, ECharacterMeshEditTool Tool, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool ImportCharacterFBX(UCharacterAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs = false);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool ImportAnimationFBX(UCharacterAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs = false);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool BuildCharacter(UCharacterAsset* Source, FString& Report);
};
