#pragma once

#include "CoreMinimal.h"
#include "Misc/Attribute.h"
#include "UObject/StrongObjectPtr.h"

class FAdvancedPreviewScene;
class FEditorViewportClient;
class FPrimitiveDrawInterface;
class FPreviewScene;
class FViewport;
class SEditorViewport;
class SWidget;
class UPrimitiveComponent;
class USkeletalMesh;
class USkeletalMeshComponent;
class UTexture2D;
class UTextureCube;
class UToolMenu;
struct FVoxelAssetThumbnailFraming;
struct FToolMenuEntry;

struct FAssetPreviewCaptureOptions
{
	FString Angle = TEXT("Current");
	FString Background = TEXT("Gray");
	int32 Scale = 1;
};

enum class EAssetPreviewGrid
{
	Voxel,
	Character,
	Object
};

namespace AssetAuthoringPreviewScene
{
	bool ConfigureLighting(FAdvancedPreviewScene& Scene, TStrongObjectPtr<UTextureCube>& NeutralSky);
	UTextureCube* GetNeutralSky(TStrongObjectPtr<UTextureCube>& NeutralSky);
	bool MakeCursorRay(FEditorViewportClient& Client, FViewport& Viewport, int32 MouseX, int32 MouseY, FVector& Origin, FVector& Direction);
	TSharedPtr<SWidget> BuildViewportToolbar(FName Name, const TSharedRef<SEditorViewport>& Viewport, TFunction<void(UToolMenu*)> AddShowOptions);
	void AddShowOptions(UToolMenu& Menu, const FText& GeometryHeading, FToolMenuEntry Grid, const FToolMenuEntry& Skeleton, const FToolMenuEntry& Collision,
		const FToolMenuEntry& Weights, const FToolMenuEntry& SoloPart, EAssetPreviewGrid GridType);
	void DrawGrid(FPrimitiveDrawInterface& Draw, EAssetPreviewGrid GridType);
	void DrawCollisionBox(FPrimitiveDrawInterface& Draw, const FTransform& Transform, const FVector& Extent);
	void DrawSocket(FPrimitiveDrawInterface& Draw, const FTransform& Transform);
	FLinearColor GetWeightColor(float Weight);
	TSharedRef<SWidget> MakeViewportPanel(const TSharedRef<SWidget>& Viewport, TAttribute<FText> Summary);
	bool SetLighting(FAdvancedPreviewScene& Scene, const FRotator& Direction, float LightIntensity, float SkyIntensity, FString& Error);
	TSharedRef<SWidget> BuildCaptureMenu(const TSharedRef<FAssetPreviewCaptureOptions>& Options, TFunction<void(const FAssetPreviewCaptureOptions&)> Capture);
	bool CaptureSubject(FEditorViewportClient& Client, FAdvancedPreviewScene& Scene, UPrimitiveComponent& Subject,
		const FBox& Bounds, TStrongObjectPtr<UTextureCube>& NeutralSky, int32 Scale, const FString& Angle, const FString& Background,
		const FString& Directory, FString& OutPath, FString& OutError);
	bool ConfigureIconScene(FPreviewScene& Scene, TStrongObjectPtr<UTextureCube>& Environment, FString& Error);
	USkeletalMeshComponent* AddSkeletalIconSubject(FPreviewScene& Scene, USkeletalMesh& Mesh);
	bool RenderIcon(FPreviewScene& Scene, TConstArrayView<UPrimitiveComponent*> Components, const FBox& Bounds,
		const FVoxelAssetThumbnailFraming& IconFraming, int32 Size, TArray<FColor>& Pixels, FString& Error);
	void InitializeIconTexture(UTexture2D& Texture, int32 Size, TConstArrayView<FColor> Pixels);
}
