#pragma once

#include "CoreMinimal.h"

class UVoxelAsset;
struct FAssetCreationRequest;
struct FAssetCreationSourceState;
class USkeletalMesh;
struct FVoxelAssetPublicationSettings;

/** Publishes framework voxel assets without depending on project gameplay classes. */
class WHFRAMEWORKEDITOR_API FAssetCreator
{
public:
	static void RegisterVoxelTemplate();
	static FAssetCreationRequest RequestForVoxel(const UVoxelAsset& InSource);
	static void RegisterWindow();
	static void UnregisterWindow();
	static void OpenWindow(const FAssetCreationRequest* InRequest = nullptr, bool bInRepublish = false);
	static void OpenReferencesWindow();
	static void RefreshReferencesWindow();

	using FAdapter = TFunction<bool(UVoxelAsset&, FString&)>;

	/** Register one adapter for a source class; the most specific registered class wins. */
	static bool RegisterAdapter(UClass* InSourceClass, FAdapter InAdapter);
	static void UnregisterAdapter(UClass* InSourceClass);
	/** Target adapters receive either the bound asset type or the class selected for creation. */
	static bool RegisterTargetAdapter(UClass* InTargetClass, FAdapter InAdapter);
	static void UnregisterTargetAdapter(UClass* InTargetClass);
	/** Classes accepted by the generic publisher and registered target adapters. */
	static TArray<UClass*> GetPublicationAssetClasses();
	static bool ValidateSource(const UVoxelAsset& InSource, FString& OutReport);
	static bool ValidateVoxelSource(UObject& InSource, FAssetCreationSourceState& OutState, FString& OutReport);
	static FString GetAssetName(const UVoxelAsset& InSource);
	static FString GetTargetPackage(const UVoxelAsset& InSource);
	static FString GetTargetPackage(const UVoxelAsset& InSource, const FVoxelAssetPublicationSettings& InSettings);
	static bool Publish(UVoxelAsset& InSource, FString& OutReport);

private:
	static bool PublishGeneric(UVoxelAsset& InSource, FString& OutReport);
	static bool UpdateSkeletalMesh(USkeletalMesh& InTarget, USkeletalMesh& InBuilt, FString& OutReport);
};
