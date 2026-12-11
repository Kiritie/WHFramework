#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "AssetSourceEditorToolset.generated.h"

	/** 检查主资产索引与导入来源；操作后由调用方显式保存资产。 */
UCLASS()
class UAssetSourceEditorToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** 按文件内容重连已跟踪的单片段 FBX。新旧文件须同时存在，预览不改源，应用后需另行保存。 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"))
	static FString RelinkCharacterAnimationFiles(const FString& SourcePath, const TArray<FString>& NewFiles, bool bApply = false);

	/** 读取 Character/Object 的源材质、各图像绑定及可选源图，不加载或修改生成材质。 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static FString InspectMeshSourceMaterials(const FString& SourcePath);

	/** 按槽重导给定通道，省略的保留。可选独立粗糙度与金属度或 G/B 合图。仅当提供完全匹配的覆盖路径时移除此槽覆盖。不保存。 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"))
	static FString ImportMeshSourceMaterialTextures(const FString& SourcePath, const FString& MaterialId,
		const FString& BaseColorFile = TEXT(""), const FString& NormalFile = TEXT(""), const FString& MetallicRoughnessFile = TEXT(""),
		const FString& ExpectedOverride = TEXT(""), const FString& RoughnessFile = TEXT(""), const FString& MetallicFile = TEXT(""));

	/** 按源材质与源图 ID 修改一个通道。ImageId 为空即清空，修改可撤销，并由调用者单独保存。 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"))
	static FString SetMeshSourceMaterialImage(const FString& SourcePath, const FString& MaterialId,
		const FString& Channel, const FString& ImageId);

	/** 按源网格部件和材质 ID 执行与详情选择器相同的子树材质分配。修改可撤销，需单独保存。 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"))
	static FString SetMeshSourcePartMaterial(const FString& SourcePath, const FString& PartId, const FString& MaterialId);

	/** Create an unsaved character source from an existing editable source or template using the normal character factory. */
	UFUNCTION(meta = (AICallable))
	static FString CreateCharacterSourceFromTemplate(const FString& SourcePath, const FString& FolderPath, const FString& AssetName);

	/** Export the stored publication request. bCrossSource writes reusable rules for templates that support it. */
	UFUNCTION(meta = (AICallable))
	static FString ExportPublicationPreset(const FString& SourcePath, const FString& TemplateName, const FString& FilePath, bool bCrossSource = false);

	/** Preview a preset against RequestJson (the current form), or the saved source request if omitted. For an update, set the target in the form. With bApply=false, bIncludePreviewRequest returns the effective preview request as JSON. Apply saves source settings only. */
	UFUNCTION(meta = (AICallable))
	static FString ImportPublicationPreset(const FString& SourcePath, const FString& TemplateName, const FString& FilePath, bool bApply,
		const FString& RequestJson = TEXT(""), bool bIncludePreviewRequest = false);

	/** Preview or republish an existing target with its saved source settings. */
	UFUNCTION(meta = (AICallable))
	static FString RepublishSavedSourceSettings(const FString& TargetPath, bool bApply);

	/** Recover an unfinished initial publication in place using its original and corrected request JSON objects. Apply requires the hash from preview. */
	UFUNCTION(meta = (AICallable))
	static FString RecoverReservedPublication(const FString& FailedCreateJson, const FString& ReplacementJson,
		const FString& ExpectedPreflightHash, bool bApply = false);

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

	/** Delete one exact saved Character, Object or Voxel source and reclaim eligible build products without a dialog. Retire its publications first. */
	UFUNCTION(meta = (AICallable))
	static FString DeleteManagedAssetSource(const FString& SourcePath);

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
