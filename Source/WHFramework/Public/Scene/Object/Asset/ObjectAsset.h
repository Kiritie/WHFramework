#pragma once

#include "Asset/Base/AssetBase.h"
#include "Engine/EngineTypes.h"
#include "Common/Asset/AssetBuild.h"
#include "Common/Asset/AssetSourceTexture.h"
#include "Common/Asset/AssetMeshSourceData.h"
#include "Common/Asset/AssetAuthoringTypes.h"
#include "ObjectAsset.generated.h"

class UMaterialInterface;
class USkeletalMesh;
class USkeleton;

USTRUCT()
struct WHFRAMEWORK_API FObjectAnimationFile
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere)
	FString Filename;

	UPROPERTY(VisibleAnywhere)
	TArray<FGuid> Clips;
};

UENUM()
enum class EObjectGenerationMaterial : uint8
{
	MeshOnly UMETA(DisplayName = "Mesh Only"),
	BaseTexture UMETA(DisplayName = "Base Textures"),
	PBR UMETA(DisplayName = "PBR Materials")
};

UENUM()
enum class EObjectGenerationTextureQuality : uint8
{
	Standard,
	Detailed
};

UENUM()
enum class EObjectGenerationOrientation : uint8
{
	Default UMETA(DisplayName = "Unreal +Y"),
	PositiveX UMETA(DisplayName = "+X"),
	NegativeX UMETA(DisplayName = "-X"),
	PositiveY UMETA(DisplayName = "+Y"),
	NegativeY UMETA(DisplayName = "-Y")
};

UENUM()
enum class EObjectGenerationSize : uint8
{
	Default UMETA(DisplayName = "Model Default"),
	Automatic UMETA(DisplayName = "Estimated Real-World Size"),
	TargetHeight UMETA(DisplayName = "Target Height")
};

USTRUCT()
struct WHFRAMEWORK_API FObjectGenerationSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Design Images", meta = (FilePathFilter = "PNG and JPEG images|*.png;*.jpg;*.jpeg", RelativeToGameDir))
	FFilePath Front;

	UPROPERTY(EditAnywhere, Category = "Design Images", meta = (FilePathFilter = "PNG and JPEG images|*.png;*.jpg;*.jpeg", RelativeToGameDir))
	FFilePath Left;

	UPROPERTY(EditAnywhere, Category = "Design Images", meta = (FilePathFilter = "PNG and JPEG images|*.png;*.jpg;*.jpeg", RelativeToGameDir))
	FFilePath Right;

	UPROPERTY(EditAnywhere, Category = "Design Images", meta = (FilePathFilter = "PNG and JPEG images|*.png;*.jpg;*.jpeg", RelativeToGameDir))
	FFilePath Back;

	UPROPERTY()
	FString Prompt;

	UPROPERTY()
	EObjectGenerationMaterial Material = EObjectGenerationMaterial::PBR;

	UPROPERTY()
	bool bUseFaceLimit = false;

	UPROPERTY()
	int32 FaceLimit = 20000;

	UPROPERTY()
	EObjectGenerationTextureQuality TextureQuality = EObjectGenerationTextureQuality::Standard;

	UPROPERTY()
	EObjectGenerationOrientation Orientation = EObjectGenerationOrientation::Default;

	UPROPERTY()
	EObjectGenerationSize Size = EObjectGenerationSize::Default;

	UPROPERTY()
	float TargetHeightCm = 100.f;
};

/** Editor source for a human or creature. Gameplay uses the built native objects. */
UCLASS(BlueprintType, meta=(DisplayName="Object Asset"))
class WHFRAMEWORK_API UObjectAsset : public UAssetBase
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

	// Only used to read sources created before object data was embedded.
	UPROPERTY()
	TArray<FVoxelAssetProduct> Inputs;

	UPROPERTY()
	TArray<FObjectAnimationFile> AnimationFiles;

	UPROPERTY(EditAnywhere, Category="Mesh")
	TMap<FName, TSoftObjectPtr<UMaterialInterface>> MaterialOverrides;

	UPROPERTY(EditAnywhere, Category="LOD")
	FAssetMeshLODSettings LOD;

	UPROPERTY(EditAnywhere, Category="Animation", meta=(AllowedClasses="/Script/IKRig.IKRigDefinition", DisplayName="SourceIKRig"))
	FSoftObjectPath SourceIKRig;

	/** Preserve an existing gameplay rig's socket contracts and animation compatibility when replacing its mesh. */
	UPROPERTY()
	TSoftObjectPtr<USkeletalMesh> AnimationReferenceMesh;

	/** Montage slot name mapped to its group on the built skeleton. */
	UPROPERTY(EditAnywhere, Category="Animation")
	TMap<FName, FName> MontageSlotGroups;

	UPROPERTY(VisibleAnywhere, Category="Build")
	FVoxelAssetBuild LastBuild;

#if WITH_EDITORONLY_DATA
	UPROPERTY(EditAnywhere, Category = "Design Images", meta = (ShowOnlyInnerProperties))
	FObjectGenerationSettings GenerationSettings;
#endif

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
