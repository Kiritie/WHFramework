#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/PrimaryAssetId.h"
#include "AssetCreationPlan.generated.h"

class UVoxelAsset;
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
	// Maps a field on the definition to compatible product kinds, in priority order.
	TMap<FName, TArray<FName>> ProductSlots;
	// Slots consumed by a source adapter rather than copied into a definition field.
	TSet<FName> SourceOnlySlots;
	TArray<FName> RequiredSlots;
	TMap<FName, FString> Defaults;
	FString DefaultSourceParameters;
	UScriptStruct* SourceSettingsType = nullptr;
	TArray<FName> SourceSettingsFields;
	// GUID fields that select a part of the main voxel source.
	TArray<FName> SourcePartFields;
	TFunction<bool(UObject&, FString&)> Validate;
	TFunction<bool(UObject&, const FAssetCreationRequest&, FString&)> ValidatePreview;
	// Source validation supplies the revision, content hash and optional build ID used by preview and commit.
	TFunction<bool(UObject&, FAssetCreationSourceState&, FString&)> ValidateSource;
	TFunction<FString(const UObject&)> SourceDefaults;
	TFunction<bool(FAssetCreationRequest&, FString&)> NormalizeRequest;
	TFunction<bool(UObject&, FAssetCreationRequest&, FString&)> InitializeSourceFields;
	TFunction<UObject*(UObject&, FName)> FieldOwner;
	TFunction<bool(UObject&, const FAssetCreationRequest&, TArray<FString>&, FString&)> InspectSource;
	TFunction<bool(UObject&, const FAssetCreationRequest&, FString&, FString&)> FingerprintInputs;
	TFunction<bool(UObject&, const FAssetCreationPlan&, TMap<FString, FString>&, TArray<FString>&, FString&)> PrepareProducts;
	// Generated fields are stored in the target asset.
	TArray<FName> GeneratedFields;
	TFunction<bool(UObject&, UObject&, FString&)> ApplyGeneratedFields;
	TFunction<void(const UObject&, TArray<FString>&)> CollectOutputs;
	// Fields modified when disconnecting this publication from its source.
	TArray<FName> SourceDeletionFields;
	TFunction<bool(UObject&, const TArray<FString>&, FString&)> DisconnectSource;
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
	bool bCreate = false;
	bool bExplicitPublicationId = false;
	bool bFieldsChanged = false;

	static bool Register(FAssetCreationTemplate InTemplate);
	static void Unregister(FName InName);
	static TArray<FName> GetTemplates();
	static const FAssetCreationTemplate* FindTemplate(FName InName);
	static bool SaveTemplate(FName InName, const FAssetCreationRequest& InRequest, FString& OutError);
	static TArray<FVoxelAssetProduct> GetSlotProducts(const UObject& Source, const TArray<FName>& Kinds);
	static bool Preview(const FAssetCreationRequest& InRequest, FAssetCreationPlan& OutPlan, FString& OutError);
	bool Execute(FString& OutResult, TMap<FString, FString>* OutPackages = nullptr) const;
	static bool Parse(const FString& InJson, FAssetCreationRequest& OutRequest, FString& OutError);
	static FString RunBatch(const FString& InJson, bool bExecute, bool* OutSucceeded = nullptr, FString* OutJson = nullptr);
	static bool ReadRequest(UObject& InTarget, FAssetCreationRequest& OutRequest, FString& OutError);
	static bool ReadPublicationReferences(TArray<TSharedPtr<FJsonValue>>& OutEntries, FString& OutError);
	static bool SyncReferences(FString& OutError);
	static bool CanOwnPublicationOutput(const FSoftObjectPath& InPath, const FSoftObjectPath& InSource);
	static bool SetPublicationOwnership(const FGuid& InPublicationId, const TArray<FString>& InOwnedOutputs, FString& OutError);
	static bool RemoveReference(const FGuid& InPublicationId, FString& OutError);
	static bool DeletePublication(const FGuid& InPublicationId, bool bExecute, TArray<FString>& OutPaths, FString& OutError);
};
