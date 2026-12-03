#pragma once

#include "Engine/DataAsset.h"
#include "Asset/Creator/AssetBuild.h"
#include "Asset/Authoring/AssetSourceTexture.h"
#include "Character/Asset/CharacterSourceData.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "CharacterAsset.generated.h"

class UMaterialInterface;
class USkeletalMesh;
class USkeleton;

USTRUCT()
struct WHFRAMEWORK_API FCharacterAnimationFile
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere)
	FString Filename;

	UPROPERTY(VisibleAnywhere)
	TArray<FGuid> Clips;
};

/** Editor source for a human or creature. Gameplay uses the built native objects. */
UCLASS(BlueprintType, meta=(DisplayName="Character Asset"))
class WHFRAMEWORK_API UCharacterAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	virtual bool IsEditorOnly() const override;
	virtual void PostLoad() override;
	virtual void PostDuplicate(EDuplicateMode::Type InMode) override;

	// Persistent identity used to match the source and its build across asset renames.
	UPROPERTY(VisibleAnywhere, Category="Asset", meta=(DisplayName="Asset ID"))
	FGuid Id;

	// Technical name retained for existing exports and builds.
	UPROPERTY()
	FName AssetName;

	UPROPERTY(EditAnywhere, Category="Asset")
	FText DisplayName;

	UPROPERTY(EditAnywhere, Category="Icon", meta=(DisplayName="Icon Framing"))
	FVoxelAssetThumbnailFraming ThumbnailFraming;

	UPROPERTY(VisibleAnywhere, Category="Source")
	FString SourceFile;

	UPROPERTY(VisibleAnywhere, Category="Source")
	FString FileHash;

	UPROPERTY()
	FCharacterSourceData Data;

	UPROPERTY()
	TArray<FAssetSourceTexture> ReferenceImages;

	UPROPERTY()
	FString ImportedDataHash;

	// Only used to read sources created before character data was embedded.
	UPROPERTY()
	TArray<FVoxelAssetProduct> Inputs;

	UPROPERTY()
	TArray<FCharacterAnimationFile> AnimationFiles;

	UPROPERTY(EditAnywhere, Category="Mesh")
	TMap<FName, TSoftObjectPtr<UMaterialInterface>> MaterialOverrides;

	UPROPERTY(EditAnywhere, Category="LOD")
	FAssetMeshLODSettings LOD;

	/** Preserve an existing gameplay rig's socket contracts and animation compatibility when replacing its mesh. */
	UPROPERTY()
	TSoftObjectPtr<USkeletalMesh> AnimationReferenceMesh;

	/** Montage slot name mapped to its group on the built skeleton. */
	UPROPERTY()
	TMap<FName, FName> MontageSlotGroups;

	UPROPERTY(VisibleAnywhere, Category="Build")
	FVoxelAssetBuild LastBuild;

#if WITH_EDITOR
	FString GetManagedDirectory() const;
	FString ResolvePublicationRoot(const FString& ConfiguredRoot) const;
	bool IsPublicationPath(const FString& Path) const;
	USkeletalMesh* GetSourceMesh() const;
	virtual void ResetPublicationForCreation() {}
	virtual void AppendBuildReferences(TArray<FVoxelAssetProduct>& Products) const {}
	virtual USkeleton* GetPublishedAnimationSkeleton() const { return nullptr; }
#endif
};
