#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "ObjectAssetEditorLibrary.generated.h"

class UObjectAsset;

UENUM(BlueprintType)
enum class EObjectMeshEditTool : uint8
{
	None,
	VertexColors,
	Skeleton,
	SkinWeights
};

USTRUCT(BlueprintType)
struct FObjectBonePlacement
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Bone")
	FName Name;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Bone")
	int32 Parent = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Bone")
	FTransform LocalTransform = FTransform::Identity;
};

/** Scripting entry points shared with the actions in the object editor. */
UCLASS()
class UObjectAssetEditorLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category="Object Editor")
	static bool OpenMeshTool(UObjectAsset* Source, EObjectMeshEditTool Tool, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Object Editor")
	static bool ImportObjectFBX(UObjectAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs = false);

	UFUNCTION(BlueprintCallable, Category="Object Editor")
	static bool ImportAnimationFBX(UObjectAsset* Source, const FString& Filename, FString& Report, bool bReplaceEditedInputs = false);

	UFUNCTION(BlueprintCallable, Category="Object Editor")
	static bool PlaceSkeleton(UObjectAsset* Source, const TArray<FObjectBonePlacement>& Placements, FString& Report);

	UFUNCTION(BlueprintCallable, Category="Object Editor")
	static bool BuildObject(UObjectAsset* Source, FString& Report);
};
