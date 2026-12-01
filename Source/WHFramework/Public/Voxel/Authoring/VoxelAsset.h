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
	virtual void InitializeNewAsset(EVoxelAssetRenderMode InRenderMode = EVoxelAssetRenderMode::Pixel);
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

	EVoxelAssetRenderMode GetRenderMode() const { return CreationMode; }

	// 保留序列化字段名以读取已有配置；该配置只用于生成 Icon。
	UPROPERTY(EditAnywhere, Category = "Icon", meta = (DisplayName = "Icon Framing"))
	FVoxelAssetThumbnailFraming ThumbnailFraming;

	UPROPERTY(VisibleAnywhere)
	FGuid Revision;

	UPROPERTY(VisibleAnywhere)
	FVoxelAssetBuild LastBuild;

	UPROPERTY(VisibleAnywhere, Category = "Publication")
	FVoxelAssetPublicationSettings GenericPublication;

	UPROPERTY(VisibleAnywhere)
	TArray<FVoxelAssetGenerationRecord> History;

private:
	// 独立字段区分新建时选择的几何类型与存量资产的旧渲染偏好。
	UPROPERTY(VisibleAnywhere, Category = "Asset")
	EVoxelAssetRenderMode CreationMode = EVoxelAssetRenderMode::Pixel;
};
