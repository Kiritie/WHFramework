#include "Voxel/Authoring/VoxelAssetEditorToolset.h"

#include "AssetCompilingManager.h"
#include "Camera/CameraTypes.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "Math/RotationMatrix.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "PreviewScene.h"
#include "RenderingThread.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UnrealClient.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "Voxel/VoxelEditorAssetIO.h"

FString UVoxelAssetEditorToolset::CaptureBuiltStaticMesh(const FString& SourcePath, FRotator Rotation, int32 Width, int32 Height, float OrthoWidth, float LightPitch, float LightYaw, float LightIntensity, float SkyIntensity)
{
	if (!IsInGameThread() || !FApp::CanEverRender())
	{
		return TEXT("Error: built mesh capture requires the editor game thread and a rendering RHI.");
	}
	if (Width < 64 || Height < 64 || Width > 4096 || Height > 4096 || !FMath::IsFinite(OrthoWidth) || OrthoWidth < 0.0f || Rotation.ContainsNaN() || !FMath::IsFinite(LightPitch) || !FMath::IsFinite(LightYaw) || !FMath::IsFinite(LightIntensity) || !FMath::IsFinite(SkyIntensity) || LightIntensity < 0.0f || LightIntensity > 20.0f || SkyIntensity < 0.0f || SkyIntensity > 20.0f)
	{
		return TEXT("Error: provide finite camera values, a nonnegative orthographic width, and dimensions between 64 and 4096.");
	}
	const UVoxelAsset* Source = LoadObject<UVoxelAsset>(nullptr, *SourcePath);
	if (!Source || !Source->LastBuild.bSaved || Source->LastBuild.SourceId != Source->Data.Id ||
		Source->LastBuild.SourceHash != FVoxelAssetEditing::Fingerprint(Source->Data))
	{
		return TEXT("Error: the saved build does not match the current voxel source.");
	}
	FString Error;
	if (!FVoxelAssetBaker::ValidateProducts(Source->LastBuild, Error, Source))
	{
		return TEXT("Error: built products failed validation: ") + Error;
	}
	TMap<FGuid, FTransform> PartTransforms;
	if (!FVoxelAssetMesh::PartTransforms(Source->Data, PartTransforms, Error))
	{
		return TEXT("Error: cannot resolve built part transforms: ") + Error;
	}
	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false));
	TStrongObjectPtr<UTextureCube> Environment(FImageUtils::CreateCheckerboardCubeTexture(FColor(200, 200, 200), FColor(200, 200, 200), 16));
	if (!Environment.IsValid())
	{
		return TEXT("Error: cannot create the neutral lighting environment.");
	}
	TArray<UObject*> CompileObjects;
	CompileObjects.Add(Environment.Get());
	TArray<UStaticMeshComponent*> Components;
	FBox Bounds(ForceInit);
	const FVoxelAssetProduct* MainProduct = Source->LastBuild.FindProduct(Source->Data.Id, TEXT("CombinedStaticMesh"));
	if (!MainProduct)
	{
		MainProduct = Source->LastBuild.FindProduct(Source->Data.Id, TEXT("StaticMesh"));
	}
	const FString CaptureGeometry = MainProduct ? MainProduct->Kind.ToString() : TEXT("PartMeshAssembly");
	if (MainProduct)
	{
		UStaticMesh* Mesh = Cast<UStaticMesh>(MainProduct->Asset.TryLoad());
		if (!Mesh)
		{
			return TEXT("Error: the built combined static mesh is unavailable.");
		}
		CompileObjects.AddUnique(Mesh);
		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetStaticMesh(Mesh);
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Scene.AddComponent(Component, FTransform::Identity);
		Components.Add(Component);
	}
	else
	{
		// A skeletal build has no combined static product. Capture its saved part
		// meshes in source pose, and identify this assembly in the receipt.
		for (const FVoxelAssetPart& Part : Source->Data.Parts)
		{
			const FVoxelAssetProduct* Product = Source->LastBuild.FindProduct(Part.Id, TEXT("PartMesh"));
			if (!Product)
			{
				continue;
			}
			UStaticMesh* Mesh = Cast<UStaticMesh>(Product->Asset.TryLoad());
			const FTransform* Transform = PartTransforms.Find(Part.Id);
			if (!Mesh || !Transform)
			{
				return TEXT("Error: a built static part mesh or its transform is unavailable.");
			}
			CompileObjects.AddUnique(Mesh);
			UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
			Component->SetStaticMesh(Mesh);
			Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Scene.AddComponent(Component, FVoxelAssetMesh::PartPivotTransform(Part, *Transform));
			Components.Add(Component);
		}
	}
	if (Components.IsEmpty())
	{
		return TEXT("Error: the saved build has no visible static part meshes.");
	}
	FAssetCompilingManager::Get().FinishCompilationForObjects(CompileObjects);
	for (UStaticMeshComponent* Component : Components)
	{
		Component->UpdateBounds();
		Bounds += Component->Bounds.GetBox();
	}
	if (!Bounds.IsValid)
	{
		return TEXT("Error: the built static part meshes have no valid bounds.");
	}
	Scene.SetSkyCubemap(Environment.Get());
	Scene.SetLightDirection(FRotator(LightPitch, LightYaw, 0.0f));
	Scene.SetLightBrightness(LightIntensity);
	Scene.SetSkyBrightness(SkyIntensity);
	TSet<UMaterialInterface*> Materials;
	for (UStaticMeshComponent* Component : Components)
	{
		for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
		{
			if (UMaterialInterface* Material = Component->GetMaterial(Index))
			{
				Materials.Add(Material);
			}
		}
	}
	const EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform_Checked(Scene.GetWorld()->GetFeatureLevel());
	for (UMaterialInterface* Material : Materials)
	{
		FMaterialResource* Resource = Material->GetMaterialResource(ShaderPlatform, EMaterialQualityLevel::Num);
		// Do not recache an already complete map: doing so can replace it with an
		// in-progress shared map on a subsequent capture.
		if (!Resource || !Resource->IsGameThreadShaderMapComplete())
		{
			Material->CacheShaders(EMaterialShaderPrecompileMode::Synchronous);
			Resource = Material->GetMaterialResource(ShaderPlatform, EMaterialQualityLevel::Num);
		}
		if (!Resource)
		{
			return FString::Printf(TEXT("Error: built mesh material has no shader resource: %s (class=%s, platform=%d)."),
				*Material->GetPathName(), *Material->GetClass()->GetName(), static_cast<int32>(ShaderPlatform));
		}
		Resource->FinishCacheShaders();
		Resource->FinishCompilation();
		if (!Resource->GetCompileErrors().IsEmpty() || !Resource->IsGameThreadShaderMapComplete())
		{
			return FString::Printf(TEXT("Error: built mesh material shader failed or is incomplete: %s (class=%s, platform=%d, quality=%d, map=%s, complete=%s, compilationFinished=%s, errors=%s)."),
				*Material->GetPathName(), *Material->GetClass()->GetName(), static_cast<int32>(ShaderPlatform), static_cast<int32>(Resource->GetQualityLevel()),
				Resource->GetGameThreadShaderMap() ? TEXT("present") : TEXT("missing"), Resource->IsGameThreadShaderMapComplete() ? TEXT("true") : TEXT("false"),
				Resource->IsCompilationFinished() ? TEXT("true") : TEXT("false"), *FString::Join(Resource->GetCompileErrors(), TEXT(" | ")));
		}
	}
	TStrongObjectPtr<UTextureRenderTarget2D> Target(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
	Target->ClearColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
	Target->InitCustomFormat(Width, Height, PF_FloatRGBA, false);
	Target->UpdateResourceImmediate(true);
	USceneCaptureComponent2D* Capture = NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient);
	Capture->TextureTarget = Target.Get();
	Capture->CaptureSource = SCS_SceneColorHDR;
	Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	Capture->ProjectionType = ECameraProjectionMode::Orthographic;
	Capture->bAutoCalculateOrthoPlanes = false;
	Capture->bUpdateOrthoPlanes = false;
	Capture->ShowFlags.SetAtmosphere(false);
	Capture->ShowFlags.SetFog(false);
	Capture->ShowFlags.SetTemporalAA(false);
	Capture->ShowFlags.SetMotionBlur(false);
	const FRotationMatrix Basis(Rotation);
	const FVector Extent = Bounds.GetExtent();
	const double HorizontalExtent = FVector::DotProduct(Extent, Basis.GetScaledAxis(EAxis::Y).GetAbs());
	const double VerticalExtent = FVector::DotProduct(Extent, Basis.GetScaledAxis(EAxis::Z).GetAbs());
	Capture->OrthoWidth = OrthoWidth > 0.0f ? OrthoWidth : FMath::Max(1.0, 2.3 * FMath::Max(HorizontalExtent, VerticalExtent * double(Width) / double(Height)));
	const double Distance = Extent.Size() * 3.0 + 100.0;
	const FVector Location = Bounds.GetCenter() - Rotation.Vector() * Distance;
	// Scene captures otherwise default to an enormous orthographic far plane,
	// wasting depth precision and producing view-dependent clipping/z-fighting.
	// Fit both planes to the transformed AABB with a safety margin.
	const double DepthExtent = FVector::DotProduct(Extent, Rotation.Vector().GetAbs());
	const double DepthMargin = FMath::Max(10.0, DepthExtent * 0.1);
	Capture->bOverride_CustomNearClippingPlane = true;
	Capture->CustomNearClippingPlane = static_cast<float>(FMath::Max(0.01, Distance - DepthExtent - DepthMargin));
	Capture->MaxViewDistanceOverride = static_cast<float>(Distance + DepthExtent + DepthMargin);
	Scene.AddComponent(Capture, FTransform(Rotation, Location));
	for (UStaticMeshComponent* Component : Components)
	{
		Capture->ShowOnlyComponent(Component);
	}
	Scene.UpdateCaptureContents();
	// Sky capture filters the cubemap on the render thread and marks the light
	// proxy dirty. Complete that work and install the updated proxy before the
	// one-shot capture, rather than relying on a later editor frame.
	FlushRenderingCommands();
	if (SkyIntensity > 0.0f && (!Scene.SkyLight || !Scene.SkyLight->IsVisible() || !Scene.SkyLight->GetProcessedSkyTexture()))
	{
		return TEXT("Error: the built mesh capture sky light is not ready (missing light, visibility, or processed cubemap).");
	}
	Scene.GetWorld()->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();
	Capture->CaptureScene();
	FlushRenderingCommands();
	TArray<FLinearColor> LinearPixels;
	FReadSurfaceDataFlags ReadFlags(RCM_MinMax);
	ReadFlags.SetLinearToGamma(false);
	if (!Target->GameThread_GetRenderTargetResource()->ReadLinearColorPixels(LinearPixels, ReadFlags, FIntRect(0, 0, Width, Height)) || LinearPixels.Num() != Width * Height)
	{
		return TEXT("Error: cannot read the built mesh capture.");
	}
	TArray<FColor> Pixels;
	Pixels.Reserve(LinearPixels.Num());
	int32 VisiblePixels = 0;
	for (const FLinearColor& Linear : LinearPixels)
	{
		const float Opacity = FMath::Clamp(1.0f - Linear.A, 0.0f, 1.0f);
		const FLinearColor StraightColor = Opacity > UE_SMALL_NUMBER ? Linear / Opacity : FLinearColor::Black;
		FColor Pixel = StraightColor.ToFColorSRGB();
		Pixel.A = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Opacity * 255.0f), 0, 255));
		if (Pixel.A == 0)
		{
			Pixel.R = Pixel.G = Pixel.B = 0;
		}
		VisiblePixels += Pixel.A > 0 ? 1 : 0;
		Pixels.Add(Pixel);
	}
	// Compare with the expected projected bounds so isolated stray pixels do
	// not count as a successful capture. This conservative threshold can flag
	// exceptionally sparse meshes; include the figures for diagnosis.
	const double ProjectedWidth = FMath::Min(static_cast<double>(Width), 2.0 * HorizontalExtent * Width / Capture->OrthoWidth);
	const double ProjectedHeight = FMath::Min(static_cast<double>(Height), 2.0 * VerticalExtent * Width / Capture->OrthoWidth);
	const int32 MinimumVisiblePixels = FMath::Max(1, FMath::CeilToInt(ProjectedWidth * ProjectedHeight * 0.001));
	if (VisiblePixels < MinimumVisiblePixels)
	{
		return FString::Printf(TEXT("Error: built mesh capture has too few visible pixels (%d, minimum %d, projected bounds %.1f x %.1f, near %.2f, far %.2f)."), VisiblePixels, MinimumVisiblePixels, ProjectedWidth, ProjectedHeight, Capture->CustomNearClippingPlane, Capture->MaxViewDistanceOverride);
	}
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation/VoxelBuiltCapture"));
	if (!IFileManager::Get().MakeDirectory(*Directory, true))
	{
		return TEXT("Error: cannot create the capture directory.");
	}
	const FString Filename = Directory / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".png"));
	const FImageView Image(Pixels.GetData(), Width, Height, 1, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	TArray64<uint8> Compressed;
	if (!FImageUtils::CompressImage(Compressed, TEXT("png"), Image, 0) || !FVoxelEditorAssetIO::SaveBytesAtomically(Compressed, Filename, Error))
	{
		return TEXT("Error: cannot save the built mesh capture: ") + Error;
	}
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("filename"), Filename);
	Result->SetStringField(TEXT("sourcePath"), Source->GetPathName());
	Result->SetStringField(TEXT("sourceRevision"), Source->Revision.ToString(EGuidFormats::DigitsWithHyphens));
	Result->SetStringField(TEXT("buildId"), Source->LastBuild.Id.ToString(EGuidFormats::DigitsWithHyphens));
	Result->SetStringField(TEXT("sourceHash"), Source->LastBuild.SourceHash);
	Result->SetStringField(TEXT("captureGeometry"), CaptureGeometry);
	Result->SetNumberField(TEXT("meshComponents"), Components.Num());
	Result->SetNumberField(TEXT("width"), Width);
	Result->SetNumberField(TEXT("height"), Height);
	Result->SetNumberField(TEXT("orthoWidth"), Capture->OrthoWidth);
	Result->SetNumberField(TEXT("visiblePixels"), VisiblePixels);
	Result->SetNumberField(TEXT("nearPlane"), Capture->CustomNearClippingPlane);
	Result->SetNumberField(TEXT("farPlane"), Capture->MaxViewDistanceOverride);
	Result->SetNumberField(TEXT("lightPitch"), LightPitch);
	Result->SetNumberField(TEXT("lightYaw"), LightYaw);
	Result->SetNumberField(TEXT("lightIntensity"), LightIntensity);
	Result->SetNumberField(TEXT("skyIntensity"), SkyIntensity);
	TSharedRef<FJsonObject> SkyDiagnostics = MakeShared<FJsonObject>();
	SkyDiagnostics->SetBoolField(TEXT("lightingShowFlag"), Capture->ShowFlags.Lighting);
	SkyDiagnostics->SetBoolField(TEXT("skyLightingShowFlag"), Capture->ShowFlags.SkyLighting);
	SkyDiagnostics->SetBoolField(TEXT("cubemapResourcePresent"), Environment->GetResource() != nullptr);
	SkyDiagnostics->SetBoolField(TEXT("cubemapIsDefaultTexture"), Environment->IsDefaultTexture());
	SkyDiagnostics->SetBoolField(TEXT("componentPresent"), Scene.SkyLight != nullptr);
	if (Scene.SkyLight)
	{
		SkyDiagnostics->SetBoolField(TEXT("componentVisible"), Scene.SkyLight->IsVisible());
		SkyDiagnostics->SetBoolField(TEXT("componentRegistered"), Scene.SkyLight->IsRegistered());
		SkyDiagnostics->SetBoolField(TEXT("renderStateCreated"), Scene.SkyLight->IsRenderStateCreated());
		SkyDiagnostics->SetBoolField(TEXT("processedTexturePresent"), Scene.SkyLight->GetProcessedSkyTexture() != nullptr);
		SkyDiagnostics->SetNumberField(TEXT("componentIntensity"), Scene.SkyLight->Intensity);
		// Record the current SH coefficients; resource presence alone does not establish usable lighting.
		const FSHVectorRGB3 Irradiance = Scene.SkyLight->GetIrradianceEnvironmentMap();
		const bool bFiniteIrradiance = FMath::IsFinite(Irradiance.R.V[0]) && FMath::IsFinite(Irradiance.G.V[0]) && FMath::IsFinite(Irradiance.B.V[0]);
		SkyDiagnostics->SetBoolField(TEXT("irradianceCoefficient0Finite"), bFiniteIrradiance);
		if (bFiniteIrradiance)
		{
			TArray<TSharedPtr<FJsonValue>> Coefficient;
			Coefficient.Add(MakeShared<FJsonValueNumber>(Irradiance.R.V[0]));
			Coefficient.Add(MakeShared<FJsonValueNumber>(Irradiance.G.V[0]));
			Coefficient.Add(MakeShared<FJsonValueNumber>(Irradiance.B.V[0]));
			SkyDiagnostics->SetArrayField(TEXT("irradianceCoefficient0RGB"), MoveTemp(Coefficient));
		}
	}
	Result->SetObjectField(TEXT("skyDiagnostics"), SkyDiagnostics);
	FString Json;
	if (!FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json)))
	{
		return TEXT("Error: capture saved but its receipt could not be serialized: ") + Filename;
	}
	return Json;
}
