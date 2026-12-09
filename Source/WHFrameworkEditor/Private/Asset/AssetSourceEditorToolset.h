#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "AssetSourceEditorToolset.generated.h"

	/** 检查主资产索引与导入来源；操作后由调用方显式保存资产。 */
UCLASS()
class UAssetSourceEditorToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** Create an unsaved character source from an existing editable source or template using the normal character factory. */
	UFUNCTION(meta = (AICallable))
	static FString CreateCharacterSourceFromTemplate(const FString& SourcePath, const FString& FolderPath, const FString& AssetName);

	/** Export the stored publication request as a reusable preset. */
	UFUNCTION(meta = (AICallable))
	static FString ExportPublicationPreset(const FString& SourcePath, const FString& TemplateName, const FString& FilePath);

	/** Import a preset into the stored request after a successful publication preview. */
	UFUNCTION(meta = (AICallable))
	static FString ImportPublicationPreset(const FString& SourcePath, const FString& TemplateName, const FString& FilePath, bool bApply);

	/** Preview or republish an existing target with its saved source settings. */
	UFUNCTION(meta = (AICallable))
	static FString RepublishSavedSourceSettings(const FString& TargetPath, bool bApply);

	/** 根据实际发布目标刷新引用面板数据。 */
	UFUNCTION(meta = (AICallable))
	static FString RefreshPublicationReferences();

	/** Run the source asset's Clean Up action for its unreferenced build products. */
	UFUNCTION(BlueprintCallable, Category = "Asset Source", meta = (AICallable))
	static FString CleanUpBuildProducts(UObject* Source);

	/** 预检或删除指定发布记录及其独占产物。 */
	UFUNCTION(meta = (AICallable))
	static FString DeletePublication(const FString& PublicationId, bool bApply);

	/** 源资产退役时，预检或删除指定发布及其同模板源配置。 */
	UFUNCTION(meta = (AICallable))
	static FString DeletePublicationWithSourceSettings(const FString& PublicationId, bool bApply);

	/** 预检已删除源资产的指定模板配置。仅在传入本次预检回执后保存目录配置。 */
	UFUNCTION(meta = (AICallable))
	static FString RetireOrphanedPublicationSourceSettings(const FString& SourcePath, const TArray<FString>& TemplateNames,
		const FString& ExpectedPreflightHash, bool bApply);

	/** 检查或修复指定重定向器，拒绝白名单以外的引用包。 */
	UFUNCTION(meta = (AICallable))
	static FString FixupRedirectorPackages(const TArray<FString>& PackageNames, const TArray<FString>& ExpectedReferencers, bool bApply);

	/** 只读查询当前 Asset Manager 中的主资产路径。 */
	UFUNCTION(meta = (AICallable))
	static FString InspectPrimaryAssetPaths(const TArray<FString>& PrimaryIds);

	UFUNCTION(meta = (AICallable))
	static FString InspectAssetSource(UObject* Asset);

	/** 只读计算单块单层 Texture2D 的源图首级原始像素哈希。 */
	UFUNCTION(meta = (AICallable))
	static FString InspectTextureSourcePixels(UObject* Asset);

	UFUNCTION(meta = (AICallable))
	static FString RelocateAssetSource(UObject* Asset, const FString& ExpectedPackage,
		const FString& ExpectedRelativeSource, const FString& ExpectedMD5, const FString& NewSource, bool bApply);

	/** 校验旧来源和新 PNG 后重导入贴图，不自动保存。 */
	UFUNCTION(meta = (AICallable))
	static FString ReimportTextureFromSource(UObject* Asset, const FString& ExpectedPackage,
		const FString& ExpectedRelativeSource, const FString& ExpectedMD5, const FString& NewSource, const FString& NewMD5, bool bApply);

	/** CSV 与简单曲线完全一致时更新来源；旧表缺少导入插值设置时仅在各行设置一致时补齐。 */
	UFUNCTION(meta = (AICallable))
	static FString RebindEquivalentCurveTableSource(UObject* Asset, const FString& ExpectedPackage,
		const FString& ExpectedRelativeSource, const FString& ExpectedMD5, const FString& NewSource, const FString& NewMD5, bool bApply);

	/** 仅在 CSV 与现有简单曲线完全一致时重导入；不自动保存。 */
	UFUNCTION(meta = (AICallable))
	static FString ReimportEquivalentCurveTable(UObject* Asset, const FString& ExpectedPackage,
		const FString& ExpectedRelativeSource, const FString& ExpectedMD5, bool bApply);

	/** 从已校验的 CSV 更新已有简单曲线键，并使曲线缓存失效；不自动保存。 */
	UFUNCTION(meta = (AICallable))
	static FString UpdateSimpleCurveTableFromSource(UObject* Asset, const FString& ExpectedPackage,
		const FString& ExpectedRelativeSource, const FString& ExpectedMD5, const FString& NewSource, const FString& NewMD5, bool bAllowNewRows, bool bApply);
};
