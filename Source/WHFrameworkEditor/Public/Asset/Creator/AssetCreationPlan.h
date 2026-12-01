#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/PrimaryAssetId.h"

class UVoxelAsset;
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
	TFunction<bool(UObject&, FString&)> ValidatePreview;
	// Source validation supplies the revision, content hash and optional build ID used by preview and commit.
	TFunction<bool(UObject&, FAssetCreationSourceState&, FString&)> ValidateSource;
	TFunction<FString(const UObject&)> SourceDefaults;
	TFunction<bool(FAssetCreationRequest&, FString&)> NormalizeRequest;
	TFunction<bool(UObject&, FAssetCreationRequest&, FString&)> InitializeSourceFields;
	TFunction<UObject*(UObject&, FName)> FieldOwner;
	TFunction<bool(UObject&, const FAssetCreationRequest&, TArray<FString>&, FString&)> InspectSource;
	TFunction<bool(UObject&, const FAssetCreationRequest&, FString&, FString&)> FingerprintInputs;
	TFunction<bool(UObject&, const FAssetCreationPlan&, TMap<FString, FString>&, TArray<FString>&, FString&)> PrepareProducts;
	// Generated fields are stored in the target asset, not in the publication JSON.
	TArray<FName> GeneratedFields;
	TFunction<bool(UObject&, UObject&, FString&)> ApplyGeneratedFields;
	TFunction<void(const UObject&, TArray<FString>&)> CollectOutputs;
	// Fields modified when disconnecting this publication from its source.
	TArray<FName> SourceDeletionFields;
	TFunction<bool(UObject&, const TArray<FString>&, FString&)> DisconnectSource;
};

struct WHFRAMEWORKEDITOR_API FAssetCreationSlot
{
	FSoftObjectPath Source;
	FSoftObjectPath Product;
	FGuid Build;
	FString SourceHash;
	bool bManagedBySourcePart = false;
};

struct WHFRAMEWORKEDITOR_API FAssetCreationRequest
{
	FName Template;
	FGuid RequestId;
	FGuid PublicationId;
	FString Name;
	FString RelativePath;
	FSoftObjectPath Target;
	FSoftObjectPath Source;
	FString SourceParameters;
	FGuid Build;
	TMap<FName, FString> Fields;
	TMap<FName, FAssetCreationSlot> Slots;
	TArray<FName> KeepCurrent;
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
	bool bCreate = false;
	bool bExplicitPublicationId = false;
	bool bFieldsChanged = false;

	static bool Register(FAssetCreationTemplate InTemplate);
	static void Unregister(FName InName);
	static TArray<FName> GetTemplates();
	static const FAssetCreationTemplate* FindTemplate(FName InName);
	static bool SaveTemplate(FName InName, const FAssetCreationRequest& InRequest, FString& OutError);
	static TArray<FVoxelAssetProduct> GetSlotProducts(const UVoxelAsset& Source, const TArray<FName>& Kinds);
	static bool Preview(const FAssetCreationRequest& InRequest, FAssetCreationPlan& OutPlan, FString& OutError);
	bool Execute(FString& OutResult, TMap<FString, FString>* OutPackages = nullptr) const;
	static bool Parse(const FString& InJson, FAssetCreationRequest& OutRequest, FString& OutError);
	static FString RunBatch(const FString& InJson, bool bExecute, bool* OutSucceeded = nullptr, FString* OutJson = nullptr);
	static bool ReadRequest(UObject& InTarget, FAssetCreationRequest& OutRequest, FString& OutError);
	static bool SyncReferences(FString& OutError);
	static bool SetPublicationOwnership(const FGuid& InPublicationId, const TArray<FString>& InOwnedOutputs, FString& OutError);
	static bool RemoveReference(const FGuid& InPublicationId, FString& OutError);
	static bool DeletePublication(const FGuid& InPublicationId, bool bExecute, TArray<FString>& OutPaths, FString& OutError);
};
