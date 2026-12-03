#pragma once

#include "CoreMinimal.h"
#include "AI/Generation/AIModelRequestOptions.h"
#include "Engine/EngineTypes.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "AI/AIRequest.h"
#include "VoxelAssetAIContract.generated.h"

class FJsonObject;
class FJsonValue;
class FProperty;

UENUM()
enum class EVoxelAssetAIScope : uint8
{
	None = 0,
	Content,
	Part UMETA(DisplayName = "Mesh"),
	Clip,
	Bone,
	Palette,
	Selection
};

UCLASS()
class WHFRAMEWORKEDITOR_API UVoxelAssetAIOptions : public UAIModelRequestOptions
{
	GENERATED_BODY()

public:
	// Kept in the request session. Preview snapshots file bytes; sending does not reread the paths.
	UPROPERTY(EditAnywhere, Transient, meta = (FilePathFilter = "png,jpg,jpeg"))
	TArray<FFilePath> ReferenceImages;


	UPROPERTY(EditAnywhere)
	EVoxelAssetAIScope Scope = EVoxelAssetAIScope::Content;

	UPROPERTY(EditAnywhere)
	FGuid ScopeId;

	UPROPERTY(VisibleAnywhere, Transient)
	TArray<FIntVector> Selection;

};

struct FVoxelAssetAIGroup
{
	FString Summary;
	TArray<FVoxelAssetEdit> Edits;
	bool bSelected = true;
};

class WHFRAMEWORKEDITOR_API FVoxelAssetAIContract
{
public:
	static constexpr int32 MaxSelectionCells = 8192;

	static FString BuildSchema();
	static TSharedPtr<FJsonObject> DescribeSourceData(const FVoxelAssetData& Data);
	static bool BuildInput(const UVoxelAsset& InAsset, const UVoxelAssetAIOptions& InOptions, const FString& InPrompt, FAIRequestInput& OutInput, FString& OutError);
	static bool Parse(const FString& InJson, TArray<TSharedPtr<FVoxelAssetAIGroup>>& OutGroups, FString& OutSummary, FString& OutError);
	static bool CheckScope(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, EVoxelAssetAIScope InScope, const FGuid& InId, FString& OutError, const TArray<FIntVector>& InSelection = {});
	static FString SerializeEdits(const TArray<FVoxelAssetEdit>& InEdits);
	static FString DescribeChanges(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter);
	static void PreserveProtectedFields(const FVoxelAssetData& InSource, TArray<FVoxelAssetEdit>& InOutEdits);

private:
	struct FChange
	{
		FName Domain;
		FGuid Id;
		bool bAdded = false;
		bool bRemoved = false;
	};

	static TSharedRef<FJsonObject> MakeObject(const TArray<TPair<FString, TSharedPtr<FJsonObject>>>& InFields);
	static TSharedRef<FJsonObject> MakeType(const FString& InType);
	static TSharedPtr<FJsonObject> MakeProperty(FProperty* InProperty, TSharedRef<FJsonObject> InDefinitions);
	static TSharedRef<FJsonObject> MakeStruct(UScriptStruct* InStruct, TSharedRef<FJsonObject> InDefinitions);
	static bool ValidateJson(const TSharedPtr<FJsonValue>& InValue, const TSharedPtr<FJsonObject>& InSchema, const TSharedPtr<FJsonObject>& InRoot, FString& OutError, int32 InDepth = 0);
	static void CollectChanges(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, TArray<FChange>& OutChanges);
	static void CollectPartBranch(const FVoxelAssetData& InData, const FGuid& InRoot, TSet<FGuid>& OutParts);
	static void CollectBoneBranch(const FVoxelAssetData& InData, const FGuid& InRoot, TSet<FGuid>& OutBones);
	static bool CheckSelectionScope(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, const FGuid& InPart, const TArray<FIntVector>& InSelection, FString& OutError);

	template<class T>
	static void AppendChanges(FName InDomain, const TArray<T>& InBefore, const TArray<T>& InAfter, TArray<FChange>& OutChanges);
};
