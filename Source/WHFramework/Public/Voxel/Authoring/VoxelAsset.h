#pragma once

#include "Asset/Base/AssetBase.h"
#include "Engine/EngineTypes.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "VoxelAsset.generated.h"

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetAISettings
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
	TArray<FFilePath> ReferenceImages_DEPRECATED;

	UPROPERTY()
	FString Prompt;
};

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

	// 保留序列化字段名以读取已有配置；该配置只用于生成 Icon。
	UPROPERTY(EditAnywhere, Category = "Icon", meta = (DisplayName = "Icon Framing"))
	FVoxelAssetThumbnailFraming ThumbnailFraming;

	UPROPERTY(VisibleAnywhere)
	FGuid Revision;

	UPROPERTY(VisibleAnywhere)
	FVoxelAssetBuild LastBuild;

	UPROPERTY(VisibleAnywhere)
	TArray<FVoxelAssetGenerationRecord> History;

#if WITH_EDITORONLY_DATA
	UPROPERTY(EditAnywhere, Category = "Design Images", meta = (ShowOnlyInnerProperties))
	FVoxelAssetAISettings AISettings;
#endif
};
