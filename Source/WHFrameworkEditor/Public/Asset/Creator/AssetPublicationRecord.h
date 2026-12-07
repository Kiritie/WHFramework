#pragma once

#include "Asset/Creator/AssetCreationPlan.h"
#include "Engine/DataAsset.h"
#include "AssetPublicationRecord.generated.h"

UCLASS(NotBlueprintable)
class WHFRAMEWORKEDITOR_API UAssetPublicationRecord final : public UDataAsset
{
	GENERATED_BODY()

public:
	virtual bool IsEditorOnly() const override { return true; }

	UPROPERTY(VisibleAnywhere, Category = "Publication", meta = (ShowOnlyInnerProperties))
	FAssetCreationRequest Request;

	// Active assets and dependencies are tracked for republishing and reference checks.
	UPROPERTY()
	TArray<TSoftObjectPtr<UObject>> Outputs;

	// The active outputs above are tracked. Retired owned products must remain eligible for safe cleanup.
	UPROPERTY(VisibleAnywhere, Category = "Outputs", meta = (Untracked, DisplayThumbnail = "false"))
	TArray<TSoftObjectPtr<UObject>> OwnedOutputs;

	UPROPERTY(VisibleAnywhere, Category = "Outputs")
	bool bOwnershipKnown = false;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication")
	int32 TemplateVersion = 0;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication")
	FString Identity;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Build")
	FString SourceHash;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Build")
	FString InputHash;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication")
	TMap<FName, FString> ManagedFields;
};

UCLASS(NotBlueprintable)
class WHFRAMEWORKEDITOR_API UAssetPublicationCatalog final : public UDataAsset
{
	GENERATED_BODY()

public:
	virtual bool IsEditorOnly() const override { return true; }

	// The explicit index must not block deleting one of its records through the publication workflow.
	UPROPERTY(VisibleAnywhere, Category = "Publications", meta = (Untracked, DisplayThumbnail = "false"))
	TArray<TSoftObjectPtr<UAssetPublicationRecord>> Records;

	// Editable publication defaults are independent of the last applied request.
	UPROPERTY()
	TArray<FAssetCreationRequest> SourceRequests;
};
