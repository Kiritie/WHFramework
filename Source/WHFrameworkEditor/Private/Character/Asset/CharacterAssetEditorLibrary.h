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

USTRUCT(BlueprintType)
struct FCharacterBonePlacement
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Bone")
	FName Name;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Bone")
	int32 Parent = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Bone")
	FTransform LocalTransform = FTransform::Identity;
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
	static bool PlaceSkeleton(UCharacterAsset* Source, const TArray<FCharacterBonePlacement>& Placements, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool SetSourceSocket(UCharacterAsset* Source, FName SocketName, FName BoneName, const FTransform& LocalTransform, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool CopySourceRuntimeIK(UCharacterAsset* Source, const UCharacterAsset* Template, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool CopyMissingSourceSockets(UCharacterAsset* Source, const UCharacterAsset* Template, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Character Editor")
	static bool BuildCharacter(UCharacterAsset* Source, FString& Report);
};
