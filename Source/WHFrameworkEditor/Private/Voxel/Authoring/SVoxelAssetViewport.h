#pragma once

#include "CoreMinimal.h"
#include "SEditorViewport.h"
#include "UObject/StrongObjectPtr.h"
#include "EditorViewportClient.h"
#include "Animation/Authoring/AnimationAuthoring.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

class FAdvancedPreviewScene;
class FVoxelAssetToolkit;
class FVoxelAssetViewportClient;
class UProceduralMeshComponent;
class UMaterialInterface;
class UTextureCube;
struct FVoxelAssetPreviewTask;

class SVoxelAssetViewport final : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(SVoxelAssetViewport) {}
		SLATE_ARGUMENT(TWeakPtr<FVoxelAssetToolkit>, Toolkit)
	SLATE_END_ARGS()

	SVoxelAssetViewport();
	virtual ~SVoxelAssetViewport() override;
	void Construct(const FArguments& InArgs);
	TSharedRef<SWidget> BuildCaptureMenu();
	TSharedRef<SWidget> BuildLightingMenu();
	void SetData(const FVoxelAssetData& InData, EVoxelAssetRenderMode InRenderMode);
	void SetPose(const FGuid& InClip, double InFrame);
	void PreviewClip(const FAnimationAuthoringClip& InClip, double InFrame);
	void FocusContent();
	void SetProjection(ELevelViewportType InType);
	FString GetCamera() const;
	bool SetCamera(const FString& Projection, const FVector& Location, const FRotator& Rotation, float FieldOfView, float OrthoZoom, FString& OutError);
	FString GetLighting() const;
	bool SetLighting(const FRotator& Direction, float LightIntensity, float SkyIntensity, FString& OutError);
	bool Capture(int32 Width, int32 Height, FString& OutPath, FString& OutError);
	bool CaptureSubject(int32 Scale, const FString& Angle, const FString& Background, FString& OutPath, FString& OutError);
	void RequestRedraw();
	void RefreshWeights();
	const FString& GetStatus() const;
	bool IsReady() const;
	bool Raycast(const FVector& InOrigin, const FVector& InDirection, FGuid& OutPart, FIntVector& OutCell, FIntVector& OutNormal) const;
	FGuid PickBone(const FVector& InOrigin, const FVector& InDirection) const;
	FVoxelAssetPolygonHit PickPolygonSurface(const FVector& InOrigin, const FVector& InDirection) const;
	void PreviewPolygonWeights(const FGuid& InPart, const TMap<int32, TArray<FVoxelAssetWeight>>& InWeights, const FGuid& InBone);
	void PreviewPolygonColors(const FGuid& InPart, const TMap<int32, FColor>& InColors);
	bool GetPartTransform(const FGuid& InPart, FTransform& OutTransform) const;

protected:
	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override;
	virtual TSharedPtr<SWidget> BuildViewportToolbar() override;
	virtual void BindCommands() override;
	virtual void OnFocusViewportToSelection() override;

private:
	friend class FVoxelAssetViewportClient;
	void ApplyMesh(FVoxelAssetMeshResult&& InMesh, EVoxelAssetRenderMode InRenderMode);
	void UpdateReferences();
	void UpdateSkin(bool bForceUpload = false);
	void DrawOverlay(const FSceneView* InView, FPrimitiveDrawInterface* InPDI) const;
	void PollMesh();
	UTextureCube* GetNeutralSky();

private:
	TWeakPtr<FVoxelAssetToolkit> Toolkit;
	TSharedPtr<FAdvancedPreviewScene> PreviewScene;
	TSharedPtr<FVoxelAssetViewportClient> Client;
	TSharedPtr<FVoxelAssetPreviewTask, ESPMode::ThreadSafe> MeshTask;
	TArray<TSharedPtr<FVoxelAssetPreviewTask, ESPMode::ThreadSafe>> RetiredTasks;
	TStrongObjectPtr<UMaterialInterface> WeightMaterial;
	TStrongObjectPtr<UTextureCube> NeutralSky;
	TArray<TArray<FLinearColor>> WeightColors;
	TObjectPtr<UProceduralMeshComponent> MeshComponent = nullptr;
	TArray<TObjectPtr<UProceduralMeshComponent>> ReferenceComponents;
	TMap<FGuid, FVoxelAssetPalette> MaterialSources;
	TMap<FGuid, TWeakObjectPtr<UMaterialInterface>> Materials;
	TArray<FVoxelAssetReference> AppliedReferences;
	FVoxelAssetData Data;
	FVoxelAssetMeshResult Mesh;
	FVoxelAssetSpatialIndex SpatialIndex;
	FAnimationAuthoringRig Rig;
	TArray<FTransform> ReferencePose;
	TArray<FTransform> ComponentPose;
	TArray<FTransform> UploadedComponentPose;
	TMap<FGuid, FTransform> PartTransforms;
	FGuid Clip;
	double Frame = 0.0;
	bool bDataReady = false;
	bool bSkyCapturePending = false;
	bool bInitialContentFocused = false;
	bool bCapturingSubject = false;
	int32 CaptureScale = 1;
	FString CaptureAngle = TEXT("Current");
	FString CaptureBackground = TEXT("Light");
	FString Status;
};
