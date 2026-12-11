#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/PrimaryAssetId.h"
#include "AssetCreationPlan.generated.h"

class UVoxelAsset;
struct FVoxelAssetBuild;
class FJsonValue;
struct FVoxelAssetProduct;
struct FAssetCreationPlan;
struct FAssetCreationRequest;

struct WHFRAMEWORKEDITOR_API FAssetCreationSourceState
{
	FGuid Revision;
	FString Hash;
	FGuid Build;
};

struct WHFRAMEWORKEDITOR_API FAssetCreationSource
{
	TFunction<FGuid(const UObject&)> GetId;
	TFunction<const FVoxelAssetBuild&(const UObject&)> GetBuild;
	TFunction<bool(UObject&, FAssetCreationSourceState&, FString&)> Validate;
	TFunction<FString(const UObject&, const FString&)> ResolveRoot;
	TFunction<bool(const UObject&, const FVoxelAssetProduct&)> IsPartProduct;
	TFunction<bool(UObject&, FString&)> CleanupBuildOutputs;
};

struct WHFRAMEWORKEDITOR_API FAssetCreationTemplate
{
	FName Name;
	int32 Version = 1;
	UClass* DefinitionClass = nullptr;
	UClass* SourceClass = nullptr;
	UClass* AlternateSourceClass = nullptr;
	bool bUsesBuild = false;
	FString Root;
	TArray<FName> Fields;
	// When set, only these definition fields may travel through a same-source preset.
	TOptional<TSet<FName>> PresetFields;
	// Maps a field on the definition to compatible product kinds, in priority order.
	TMap<FName, TArray<FName>> ProductSlots;
	// Slots consumed by a source adapter rather than copied into a definition field.
	TSet<FName> SourceOnlySlots;
	TArray<FName> RequiredSlots;
	TMap<FName, FString> Defaults;
	FString DefaultSourceParameters;
	TArray<UScriptStruct*> SourceSettingsTypes;
	TArray<FName> SourceSettingsFields;
	// GUID fields that select a part of the main voxel source.
	TArray<FName> SourcePartFields;
	TFunction<bool(UObject&, FString&)> Validate;
	TFunction<bool(UObject&, const FAssetCreationRequest&, FString&)> ValidatePreview;
	// Source validation supplies the revision, content hash and optional build ID used by preview and commit.
	TFunction<bool(UObject&, FAssetCreationSourceState&, FString&)> ValidateSource;
	TFunction<FString(const UObject&)> SourceDefaults;
	// Presets contain reusable settings, not a source, build or publication identity.
	TFunction<bool(UObject*, const FString&, FString&, bool&, FString&)> ExportPresetParameters;
	TFunction<bool(UObject*, const FString&, FString&, FString&)> ImportPresetParameters;
	TFunction<bool(const FAssetCreationRequest&, FString&, FString&)> ExportCrossSourcePreset;
	TFunction<bool(const FAssetCreationRequest&, const FString&, FString&, FString&)> ImportCrossSourcePreset;
	TFunction<bool(FAssetCreationRequest&, FString&)> NormalizeRequest;
	// Allows a template to verify a replacement source for an existing publication.
	TFunction<bool(const FAssetCreationRequest&, const FAssetCreationRequest&)> CanMigrateSource;
	TFunction<bool(UObject&, FAssetCreationRequest&, FString&)> InitializeSourceFields;
	TFunction<UObject*(UObject&, FName)> FieldOwner;
	TFunction<bool(UObject&, const FAssetCreationRequest&, TArray<FString>&, FString&)> InspectSource;
	TFunction<bool(UObject&, const FAssetCreationRequest&, FString&, FString&)> FingerprintInputs;
	TFunction<bool(UObject&, const FAssetCreationPlan&, TMap<FString, FString>&, TArray<FString>&, FString&)> PrepareProducts;
	// Generated fields are stored in the target asset.
	TArray<FName> GeneratedFields;
	TFunction<bool(UObject&, const FAssetCreationRequest&, UObject&, FString&)> ApplyGeneratedFields;
	TFunction<void(const UObject&, TArray<FString>&)> CollectOutputs;
};

USTRUCT()
struct WHFRAMEWORKEDITOR_API FAssetCreationSlot
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Binding", meta = (AllowedClasses = "/Script/CoreUObject.Object", DisplayThumbnail = "false"))
	FSoftObjectPath Source;

	UPROPERTY(VisibleAnywhere, Category = "Binding", meta = (AllowedClasses = "/Script/CoreUObject.Object", DisplayThumbnail = "false"))
	FSoftObjectPath Product;

	UPROPERTY(VisibleAnywhere, Category = "Build", meta = (DisplayName = "Build ID"))
	FGuid Build;

	UPROPERTY(VisibleAnywhere, Category = "Build")
	FString SourceHash;

	UPROPERTY(VisibleAnywhere, Category = "Binding")
	bool bManagedBySourcePart = false;
};

USTRUCT()
struct WHFRAMEWORKEDITOR_API FAssetCreationRequest
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Publication")
	FName Template;

	UPROPERTY(VisibleAnywhere, Category = "Publication", meta = (DisplayName = "Request ID"))
	FGuid RequestId;

	UPROPERTY(VisibleAnywhere, Category = "Publication", meta = (DisplayName = "Publication ID"))
	FGuid PublicationId;

	UPROPERTY(VisibleAnywhere, Category = "Publication")
	FString Name;

	UPROPERTY(VisibleAnywhere, Category = "Publication")
	FString RelativePath;

	UPROPERTY(VisibleAnywhere, Category = "Publication", meta = (AllowedClasses = "/Script/CoreUObject.Object", DisplayThumbnail = "false"))
	FSoftObjectPath Target;

	UPROPERTY(VisibleAnywhere, Category = "Publication", meta = (AllowedClasses = "/Script/CoreUObject.Object", DisplayThumbnail = "false"))
	FSoftObjectPath Source;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication", meta = (MultiLine = true))
	FString SourceParameters;

	UPROPERTY(VisibleAnywhere, Category = "Build", meta = (DisplayName = "Build ID"))
	FGuid Build;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication")
	TMap<FName, FString> Fields;

	UPROPERTY(VisibleAnywhere, Category = "Publication")
	TMap<FName, FAssetCreationSlot> Slots;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication")
	TArray<FName> KeepCurrent;

	UPROPERTY(VisibleAnywhere, AdvancedDisplay, Category = "Publication")
	TArray<FName> Overwrite;
};

struct WHFRAMEWORKEDITOR_API FAssetCreationPlan
{
	FAssetCreationRequest Request;
	FString Package;
	FPrimaryAssetId Identity;
	FGuid SourceRevision;
	FString SourceHash;
	FString InputHash;
	int32 Version = 0;
	TMap<FName, FString> Before;
	TMap<FName, FString> After;
	TMap<FName, FString> Managed;
	TMap<FName, FGuid> SlotRevisions;
	TMap<FName, FString> Conflicts;
	TMap<FName, FSoftObjectPath> RelatedOwners;
	TArray<FString> Steps;
	FString PreviousRecord;
	FName PreviousPublicationRecordPackage;
	TSet<FName> PreviousOwnedPackages;
	TArray<FString> HistoricalOutputs;
	TArray<FString> HistoricalOwned;
	bool bRepairOutputMetadata = false;
	FString ReservationRecoveryHash;
	FString VerifiedFailedCreateJson;
	FAssetCreationRequest FailedCreationRequest;
	bool bCreate = false;
	bool bResumeReservation = false;
	bool bExplicitPublicationId = false;
	bool bFieldsChanged = false;

	static void SetPublicationFolderHidden(bool bHidden);
	static bool Register(FAssetCreationTemplate InTemplate);
	static void Unregister(FName InName);
	static bool RegisterSource(UClass* InClass, FAssetCreationSource InSource);
	static void UnregisterSource(UClass* InClass);
	static bool IsBuildSource(const UClass* InClass);
	static bool CleanUpSourceBuild(UObject& Source, FString& OutWarning);
	static bool HasSourcePublication(const FSoftObjectPath& InSource);
	static bool ReadSourceRequest(const FSoftObjectPath& InSource, FName InTemplate, FAssetCreationRequest& OutRequest);
	static bool SaveSourceRequests(const TArray<FAssetCreationRequest>& InRequests, FString& OutError);
	static bool RetireOrphanedSourceRequests(const FSoftObjectPath& InSource, const TArray<FName>& InTemplates, bool bExecute,
		const FString& ExpectedPreflightHash, FString& OutPreflightHash, TArray<FAssetCreationRequest>& OutRequests, FString& OutError);
	static bool ExportPreset(const FAssetCreationRequest& InRequest, const FString& InPath, FString& OutError, bool bCrossSource = false);
	static bool ImportPreset(FAssetCreationRequest& InOutRequest, const FString& InPath, FString& OutError);
	static TArray<FName> GetTemplates();
	static const FAssetCreationTemplate* FindTemplate(FName InName);
	static FString ResolveTargetRoot(const FAssetCreationTemplate& InTemplate, const FSoftObjectPath& InSource);
	static TArray<FVoxelAssetProduct> GetSlotProducts(const UObject& Source, const TArray<FName>& Kinds);
	static bool Preview(const FAssetCreationRequest& InRequest, FAssetCreationPlan& OutPlan, FString& OutError);
	static bool PreviewReservationRecovery(const FAssetCreationRequest& InFailedCreation, const FAssetCreationRequest& InReplacement,
		FAssetCreationPlan& OutPlan, FString& OutError);
	void MarkReservedTarget(UObject& Target) const;
	bool Execute(FString& OutResult, TMap<FString, FString>* OutPackages = nullptr) const;
	static bool Parse(const FString& InJson, FAssetCreationRequest& OutRequest, FString& OutError, bool bNormalizeTargetRelativePath = true);
	static FString RunBatch(const FString& InJson, bool bExecute, bool* OutSucceeded = nullptr, FString* OutJson = nullptr);
	static bool ReadRequest(UObject& InTarget, FAssetCreationRequest& OutRequest, FString& OutError);
	static bool ReadPublicationReferences(TArray<TSharedPtr<FJsonValue>>& OutEntries, FString& OutError);
	static bool SyncReferences(FString& OutError);
	static bool CanOwnPublicationOutput(const FSoftObjectPath& InPath, const FSoftObjectPath& InSource);
	static bool SetPublicationOwnership(const FGuid& InPublicationId, const TArray<FString>& InOwnedOutputs, FString& OutError);
	static bool RemoveReference(const FGuid& InPublicationId, FString& OutError);
	static bool DeletePublication(const FGuid& InPublicationId, bool bExecute, TArray<FString>& OutPaths, FString& OutError, bool bRemoveSourceSettings = false);

private:
	static bool PreviewInternal(const FAssetCreationRequest& InRequest, const FAssetCreationRequest* InFailedCreation,
		FAssetCreationPlan& OutPlan, FString& OutError);
};
