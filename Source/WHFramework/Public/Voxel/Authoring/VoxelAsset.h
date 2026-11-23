#pragma once

#include "Asset/Base/AssetBase.h"
#include "Voxel/Authoring/VoxelAssetPublication.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "VoxelAsset.generated.h"

UCLASS()
class WHFRAMEWORK_API UVoxelAsset : public UAssetBase
{
	GENERATED_BODY()

public:
	UVoxelAsset(const FObjectInitializer& ObjectInitializer);

	virtual bool IsEditorOnly() const override;
	virtual void PostLoad() override;
	virtual void PostDuplicate(EDuplicateMode::Type InMode) override;
	virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;

#if WITH_EDITOR
	virtual void InitializeNewAsset();
	virtual void PostEditChangeProperty(FPropertyChangedEvent& InEvent) override;
	virtual void PostEditUndo() override;
	FString GetContentMount() const;
	FString GetPublicationName(FName InAssetName) const;
	FString GetManagedRoot() const;
	FString ResolvePublicationRoot(const FString& InConfiguredRoot) const;
	bool IsPublicationPath(const FString& InPackageName) const;
	void SetManagedPaths(FVoxelAssetData& InOutData, const FString& InDomain = FString()) const;

	// 白名单扩展由实际资产类提供，编辑器恢复层不依赖项目类型。
	virtual TArray<FName> GetRecoveryProperties() const;
#endif

	UPROPERTY(VisibleAnywhere)
	FVoxelAssetData Data;

	UPROPERTY(EditAnywhere, Category = "Asset")
	EVoxelAssetRenderMode RenderMode = EVoxelAssetRenderMode::Pixel;

	UPROPERTY(EditAnywhere, Category = "Thumbnail")
	FVoxelAssetThumbnailFraming ThumbnailFraming;

	// 以部件标识保存像素覆盖。全局使用像素时保留这些设置供切回低多边形时使用。
	UPROPERTY()
	TSet<FGuid> PixelRenderParts;

	UPROPERTY(VisibleAnywhere)
	FGuid Revision;

	UPROPERTY(VisibleAnywhere)
	FVoxelAssetBuild LastBuild;

	UPROPERTY(VisibleAnywhere, Category = "Publication")
	FVoxelAssetPublicationSettings GenericPublication;

	UPROPERTY(VisibleAnywhere)
	TArray<FVoxelAssetGenerationRecord> History;
};
