#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "VoxelAssetEditorToolset.generated.h"

class SVoxelAssetViewport;

/** 使用与体素编辑器相同的事务和校验修改可编辑源资产。 */
UCLASS()
class UVoxelAssetEditorToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** 核验事务备份中恢复的生成包，并更新当前构建清单；需单独保存源资产。 */
	UFUNCTION(meta = (AICallable))
	static FString AdoptRestoredBuildProduct(const FString& SourcePath, const FString& ExpectedRevision, const FString& ExpectedBuild, const FString& ProductPath, const FString& BackupBuild);

	/** 为旧版 IK 节点补充稳定身份，使用源资产事务并保留已有有效 ID。 */
	UFUNCTION(meta = (AICallable))
	static FString MigrateIKIdentities(const FString& SourcePath, const FString& ExpectedRevision);

	/** 按放置坐标批量修改预制体单元；JSON 提供每格的预期值和目标值，修改后需单独保存。 */
	UFUNCTION(meta = (AICallable))
	static FString EditPrefabCells(const FString& AssetPath, const FString& EditsJson);

	/** 读取当前体素资产预览相机；不修改源资产。 */
	UFUNCTION(meta = (AICallable))
	static FString GetPreviewCamera(const FString& SourcePath);

	/** 设置预览相机，Projection 为 Perspective、Front、Back、Left、Right、Top 或 Bottom。 */
	UFUNCTION(meta = (AICallable))
	static FString SetPreviewCamera(const FString& SourcePath, const FString& Projection, FVector Location, FRotator Rotation, float FieldOfView, float OrthoZoom);

	/** 采集当前预览视口为 PNG，保持比例且不放大，Width/Height 为像素上限；返回 Saved 路径，不构建或发布资产。 */
	UFUNCTION(meta = (AICallable))
	static FString CapturePreview(const FString& SourcePath, int32 Width = 1024, int32 Height = 1024);

	/** 按当前预览姿态采集主体并留边；Scale 为 1、2 或 4，Angle 为 Current、Front、Back、Left、Right、FrontLeft 或 FrontRight，Background 为 Light、Gray、Dark 或 Transparent。 */
	UFUNCTION(meta = (AICallable))
	static FString CapturePreviewSubject(const FString& SourcePath, int32 Scale = 1, const FString& Angle = TEXT("Current"), const FString& Background = TEXT("Light"));

	/** 读取当前体素预览的方向光与天空光状态；不修改源资产。 */
	UFUNCTION(meta = (AICallable))
	static FString GetPreviewLighting(const FString& SourcePath);

	/** 设置当前体素预览方向光角度及主光、天空光强度；设置只作用于此预览场景。 */
	UFUNCTION(meta = (AICallable))
	static FString SetPreviewLighting(const FString& SourcePath, FRotator Direction, float LightIntensity, float SkyIntensity);

	/** 在独立预览场景中拍摄已保存构建的静态网格；优先合并主体，回执标明产物类型。Rotation 为相机朝向，OrthoWidth 为 0 时自动取景。 */
	UFUNCTION(meta = (AICallable))
	static FString CaptureBuiltStaticMesh(const FString& SourcePath, FRotator Rotation, int32 Width = 1024, int32 Height = 1024, float OrthoWidth = 0.0f, float LightPitch = -45.0f, float LightYaw = -45.0f, float LightIntensity = 2.0f, float SkyIntensity = 1.0f);

	/** 使用标准工厂创建未保存的体素源资产；ClassPath 为空时使用框架基础类。 */
	UFUNCTION(meta = (AICallable))
	static FString CreateSource(const FString& FolderPath, const FString& AssetName, const FString& ClassPath, const FString& RenderMode = TEXT("Pixel"));

	/** 将源数据复制到独立的体素资产，保留目标资产的身份和管理路径；需单独保存。 */
	UFUNCTION(meta = (AICallable))
	static FString CopySourceData(const FString& SourcePath, const FString& ExpectedSourceRevision, const FString& TargetPath, const FString& ExpectedTargetRevision);

	/** 绑定同一内容挂载点内已保存的发布目标；需单独保存源资产。 */
	UFUNCTION(meta = (AICallable))
	static FString BindPublicationTarget(const FString& SourcePath, const FString& ExpectedRevision, const FString& TargetPath);

	/** 读取源数据及版本，用于准备后续编辑。 */
	UFUNCTION(meta = (AICallable))
	static FString GetSource(const FString& SourcePath);

	/** 导出包含源数据、历史与恢复属性的校验快照；默认不压缩。 */
	UFUNCTION(meta = (AICallable))
	static FString ExportSnapshot(const FString& SourcePath, const FString& Filename, bool bCompress = false);

	/** 按当前版本恢复同一源资产的快照；操作可撤销，资产需单独保存。 */
	UFUNCTION(meta = (AICallable))
	static FString ImportSnapshot(const FString& SourcePath, const FString& ExpectedRevision, const FString& Filename);

	/** 从主文件与独立部件文件一次导入低多边形表面、厘米偏移和可选顶点权重。 */
	UFUNCTION(meta = (AICallable))
	static FString ImportPolygonAssembly(const FString& SourcePath, const FString& ExpectedRevision, const FString& Filename);

	/** 导入低多边形部件的顶点、三角索引、顶点色和权重。PaletteId 为空时沿用已有绑定或首项。 */
	UFUNCTION(meta = (AICallable))
	static FString ImportPolygonSurface(const FString& SourcePath, const FString& ExpectedRevision, const FString& PartId, const FString& Filename, const FString& PaletteId = TEXT(""));

	/** 导出可重新导入的低多边形部件顶点、三角索引、顶点色和权重；完整资产使用快照。 */
	UFUNCTION(meta = (AICallable))
	static FString ExportPolygonSurface(const FString& SourcePath, const FString& PartId, const FString& Filename);

	/** 按顶点索引和骨骼名导入权重，校验当前网格、参考骨架和源版本。 */
	UFUNCTION(meta = (AICallable))
	static FString ImportPolygonWeights(const FString& SourcePath, const FString& ExpectedRevision, const FString& PartId, const FString& Filename);

	/** 导出当前部件的顶点权重和绑定模板。 */
	UFUNCTION(meta = (AICallable))
	static FString ExportPolygonWeights(const FString& SourcePath, const FString& PartId, const FString& Filename);

	/** 按源资产 GUID 查询其路径及所属挂载点下的外部资产目录。 */
	UFUNCTION(meta = (AICallable))
	static FString FindSourceByGuid(const FString& SourceGuid);

	/** 返回可提交的操作类型及字段结构。 */
	UFUNCTION(meta = (AICallable))
	static FString DescribeEdits(const FString& SourcePath = TEXT(""));

	/** 使用读取时的版本提交操作数组或模型响应格式的全部操作组；资产需单独保存。 */
	UFUNCTION(meta = (AICallable))
	static FString ApplyEdits(const FString& SourcePath, const FString& ExpectedRevision, const FString& EditsJson);

	/** 设置静态网格 LOD 的三角形比例和屏幕阈值；需单独保存并重新构建。 */
	UFUNCTION(meta = (AICallable))
	static FString SetStaticLOD(const FString& SourcePath, const FString& ExpectedRevision, const TArray<float>& TriangleRatios,
		const TArray<float>& ScreenSizes, bool bEnableStaticFoliageWind = false);

	/** 修改指定部件的局部变换，不传输或替换其体素单元；需单独保存并重新构建。 */
	UFUNCTION(meta = (AICallable))
	static FString SetPartTransform(const FString& SourcePath, const FString& ExpectedRevision, const FString& PartId, FTransform Transform);

	/** 使用体素资产编辑器现有的保存、构建、校验和提交流程。 */
	UFUNCTION(meta = (AICallable))
	static FString BuildSource(const FString& SourcePath);

	/** 配置普通体素源的发布名称、相对目录和未绑定时创建的目标类；需单独保存。 */
	UFUNCTION(meta = (AICallable))
	static FString ConfigurePublication(const FString& SourcePath, const FString& ExpectedRevision, const FString& AssetName, const FString& RelativePath, const FString& AssetClassPath);

	/** 使用体素编辑器相同的发布器发布已保存的构建。 */
	UFUNCTION(meta = (AICallable))
	static FString PublishSource(const FString& SourcePath);

	/** Preview or apply a JSON array of Asset Creator requests. */
	UFUNCTION(BlueprintCallable, Category = "Asset Creator", meta = (AICallable))
	static FString CreateAssets(const FString& RequestsJson, bool bExecute = false);

	UFUNCTION(BlueprintCallable, Category = "Asset Creator", meta = (AICallable))
	static FString GetCreationRecord(const FString& TargetPath);

private:
	static TSharedPtr<SVoxelAssetViewport> FindPreview(const FString& SourcePath);
};
