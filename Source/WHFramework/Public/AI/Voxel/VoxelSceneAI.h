#pragma once

#include "AI/AIRequest.h"
#include "AI/Generation/AIModelRequestOptions.h"
#include "Common/Base/WHObject.h"
#include "UObject/PrimaryAssetId.h"
#include "Voxel/Save/VoxelDeltaTypes.h"
#include "VoxelSceneAI.generated.h"

struct FVoxelSceneEditContext;
class FAIRequestSession;
class FVoxelPrefabEditCapture;

DECLARE_MULTICAST_DELEGATE(FVoxelSceneAIStatusChanged);

UCLASS(EditInlineNew, DefaultToInstanced)
class WHFRAMEWORK_API UVoxelSceneAIOptions : public UAIModelRequestOptions
{
	GENERATED_BODY()
};

/** Prepares, validates and applies a proposed voxel scene edit. */
UCLASS()
class WHFRAMEWORK_API UVoxelSceneAI : public UWHObject
{
	GENERATED_BODY()

public:
	UVoxelSceneAI();
	void Terminate();
	void Refresh(float InDeltaTime);
	FVoxelSceneAIStatusChanged OnStatusChanged;

	UFUNCTION(BlueprintCallable, Category = "Voxel|AI")
	bool Generate(const FString& InPrompt, FString& OutError);
	bool GenerateWithImages(const FString& InPrompt, const TArray<FAIRequestImage>& InImages, FString& OutError);

	UFUNCTION(BlueprintCallable, Category = "Voxel|AI")
	bool Confirm(FString& OutError);

	UFUNCTION(BlueprintCallable, Category = "Voxel|AI")
	void Cancel();
	void Discard();
	bool IsGenerating() const;

	UFUNCTION(BlueprintPure, Category = "Voxel|AI")
	FString GetStatus() const { return Status; }
	bool HasStatusError() const { return bStatusError; }

	UFUNCTION(BlueprintPure, Category = "Voxel|AI")
	FString GetCandidateDetails() const { return CandidateDetails; }

	UFUNCTION(BlueprintPure, Category = "Voxel|AI")
	bool HasCandidate() const { return !Candidate.IsEmpty() || !ObjectPreview.IsEmpty(); }

	UPROPERTY(EditAnywhere, Instanced, Category = "Voxel|AI")
	TObjectPtr<UVoxelSceneAIOptions> Settings;

	UPROPERTY(EditAnywhere, Category = "Voxel|AI")
	FIntVector Origin = FIntVector::ZeroValue;

	UPROPERTY(EditAnywhere, Category = "Voxel|AI")
	FIntVector Min;

	UPROPERTY(EditAnywhere, Category = "Voxel|AI")
	FIntVector Max;

	UPROPERTY(EditAnywhere, Category = "Voxel|AI")
	TArray<FPrimaryAssetId> AllowedTypes;

	UPROPERTY(EditAnywhere, Category = "Voxel|AI", meta = (ClampMin = "1", ClampMax = "4096"))
	int32 MaxCells = 4096;

private:
	void SetStatus(FString InStatus, bool bInError = false);
	void Complete(const FAIRequestResult& InResult);
	void ClearCandidate();

	TSharedPtr<FAIRequestSession, ESPMode::ThreadSafe> Session;
	TSharedPtr<FVoxelPrefabEditCapture, ESPMode::ThreadSafe> CaptureJob;
	FGuid PreparationId;
	bool bPreparingInput = false;
	TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> PreparationCancellation;
	TSharedPtr<FVoxelSceneEditContext> FrozenContext;
	TWeakObjectPtr<UWorld> FrozenWorld;
	FGuid FrozenWorldEpoch;
	uint64 FrozenVoxelWorldEpoch = 0;
	uint64 FrozenRegistryHash = 0;
	TArray<FVoxelCellEdit> Candidate;
	TArray<FIntVector> ObjectPreview;
	FString CandidateArguments;
	FString CandidateDetails;
	float CandidateValidationElapsed = 0.f;
	FString Status;
	bool bStatusError = false;
};
