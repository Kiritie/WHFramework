#include "Common/Asset/AssetAuthoringPreviewScene.h"

#include "AdvancedPreviewScene.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "Engine/Texture2D.h"
#include "Components/SkeletalMeshComponent.h"
#include "AssetCompilingManager.h"
#include "Components/SkyLightComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/FileManager.h"
#include "HighResScreenshot.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "PrimitiveDrawingUtils.h"
#include "RenderingThread.h"
#include "SceneManagement.h"
#include "SEditorViewport.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "ViewportToolbar/UnrealEdViewportToolbar.h"
#include "ViewportToolbar/UnrealEdViewportToolbarContext.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#include "EditorViewportClient.h"
#include "Engine/TextureCube.h"
#include "ImageUtils.h"
#include "Materials/MaterialInterface.h"
#include "SceneView.h"
#include "Viewports.h"

bool AssetAuthoringPreviewScene::ConfigureLighting(FAdvancedPreviewScene& Scene, TStrongObjectPtr<UTextureCube>& NeutralSky)
{
	if (Scene.SkyLight)
	{
		// 给当前场景补中性环境光，仍保留共享配置原值。
		if (!Scene.SkyLight->Cubemap)
		{
			Scene.SetSkyCubemap(GetNeutralSky(NeutralSky));
		}
		Scene.SkyLight->SetVisibility(true);
		if (Scene.SkyLight->Intensity <= 0.f)
		{
			Scene.SetSkyBrightness(1.f);
		}
	}
	Scene.SetFloorVisibility(true, true);
	Scene.SetEnvironmentVisibility(true, true);
	return Scene.SkyLight != nullptr;
}

UTextureCube* AssetAuthoringPreviewScene::GetNeutralSky(TStrongObjectPtr<UTextureCube>& NeutralSky)
{
	if (!NeutralSky.IsValid())
	{
		const FColor Neutral(200, 200, 200);
		NeutralSky.Reset(FImageUtils::CreateCheckerboardCubeTexture(Neutral, Neutral, 16));
		if (NeutralSky.IsValid())
		{
			TArray<UObject*> Objects{NeutralSky.Get()};
			FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
		}
	}
	return NeutralSky.Get();
}

bool AssetAuthoringPreviewScene::MakeCursorRay(FEditorViewportClient& Client, FViewport& Viewport, int32 MouseX, int32 MouseY,
	FVector& Origin, FVector& Direction)
{
	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(&Viewport, Client.GetScene(), Client.EngineShowFlags).SetRealtimeUpdate(true));
	FSceneView* View = Client.CalcSceneView(&ViewFamily);
	if (!View)
	{
		return false;
	}
	const FViewportCursorLocation Cursor(View, &Client, MouseX, MouseY, true);
	Origin = Cursor.GetOrigin();
	Direction = Cursor.GetDirection().GetSafeNormal();
	return !Direction.IsNearlyZero();
}

#define LOCTEXT_NAMESPACE "AssetAuthoringPreviewScene"

namespace
{
	constexpr int32 MinGridSize = 5;
	constexpr int32 MaxGridSize = 100;
	const TCHAR* const GridSettingsSection = TEXT("WHFramework.AssetPreviewGrid");

	struct FPreviewGridSize
	{
		FPreviewGridSize(const TCHAR* InKey, int32 InDefault)
			: Key(InKey), Value(InDefault)
		{
			GConfig->GetInt(GridSettingsSection, Key, Value, GEditorPerProjectIni);
			Value = FMath::Clamp(Value, MinGridSize, MaxGridSize);
			SavedValue = Value;
		}

		const TCHAR* Key;
		int32 Value;
		int32 SavedValue;
	};

	FPreviewGridSize& GetPreviewGridSize(EAssetPreviewGrid InType)
	{
		static FPreviewGridSize Sizes[] =
		{
			{TEXT("VoxelGridSize"), 25},
			{TEXT("CharacterGridSize"), 10},
			{TEXT("ObjectGridSize"), 25}
		};
		return Sizes[static_cast<int32>(InType)];
	}
}

TSharedPtr<SWidget> AssetAuthoringPreviewScene::BuildViewportToolbar(FName ViewportToolbarName,
	const TSharedRef<SEditorViewport>& Viewport, TFunction<void(UToolMenu*)> AddShowOptions)
{
	if (!UToolMenus::Get()->IsMenuRegistered(ViewportToolbarName))
	{
		UToolMenu* const Menu = UToolMenus::Get()->RegisterMenu(ViewportToolbarName, NAME_None, EMultiBoxType::SlimHorizontalToolBar);
		Menu->StyleName = TEXT("ViewportToolbar");
		FToolMenuSection& Section = Menu->AddSection(TEXT("View"));
		Section.AddEntry(UE::UnrealEd::CreateCameraSubmenu(UE::UnrealEd::FViewportCameraMenuOptions().ShowAll()));
		Section.AddEntry(UE::UnrealEd::CreateViewModesSubmenu());
		Section.AddEntry(UE::UnrealEd::CreateShowSubmenu(FNewToolMenuDelegate::CreateLambda([AddShowOptions = MoveTemp(AddShowOptions)](UToolMenu* ShowMenu)
		{
			if (AddShowOptions) AddShowOptions(ShowMenu);
		})));
		FToolMenuSection& Transform = Menu->AddSection(TEXT("Transform"));
		Transform.AddEntry(UE::UnrealEd::CreateTransformsSubmenu());
		Transform.AddEntry(UE::UnrealEd::CreateSnappingSubmenu());
	}
	FToolMenuContext Context;
	Context.AppendCommandList(Viewport->GetCommandList());
	Context.AddObject(UE::UnrealEd::CreateViewportToolbarDefaultContext(Viewport));
	return UToolMenus::Get()->GenerateWidget(ViewportToolbarName, Context);
}

void AssetAuthoringPreviewScene::AddShowOptions(UToolMenu& Menu, const FText& GeometryHeading, FToolMenuEntry Grid, const FToolMenuEntry& Skeleton,
	const FToolMenuEntry& Collision, const FToolMenuEntry& Weights, const FToolMenuEntry& SoloPart, EAssetPreviewGrid GridType)
{
	FToolMenuSection& ViewSection = Menu.AddSection(TEXT("AssetDisplay"), LOCTEXT("ViewportDisplay", "Viewport"));
	Grid.Icon = FSlateIcon(FAppStyle::GetAppStyleSetName(), "ViewportToolbar.SetShowGrid");
	ViewSection.AddEntry(Grid);
	const TWeakPtr<FEditorViewportClient> Client = UUnrealEdViewportToolbarContext::GetEditorViewportClient(Menu.Context);
	const auto UpdateGrid = [GridType, Client](int32 InSize)
	{
		GetPreviewGridSize(GridType).Value = FMath::Clamp(InSize, MinGridSize, MaxGridSize);
		if (const TSharedPtr<FEditorViewportClient> View = Client.Pin()) View->Invalidate();
	};
	const auto SaveGrid = [GridType, UpdateGrid](int32 InSize)
	{
		UpdateGrid(InSize);
		FPreviewGridSize& Size = GetPreviewGridSize(GridType);
		if (Size.Value == Size.SavedValue) return;
		GConfig->SetInt(GridSettingsSection, Size.Key, Size.Value, GEditorPerProjectIni);
		GConfig->Flush(false, GEditorPerProjectIni);
		Size.SavedValue = Size.Value;
	};
	ViewSection.AddEntry(FToolMenuEntry::InitWidget(TEXT("GridSize"),
		SNew(SBox).WidthOverride(100.f)
		[
			SNew(SSpinBox<int32>)
			.MinValue(MinGridSize)
			.MaxValue(MaxGridSize)
			.MinSliderValue(MinGridSize)
			.MaxSliderValue(MaxGridSize)
			.Delta(1)
			.Value_Lambda([GridType] { return GetPreviewGridSize(GridType).Value; })
			.OnValueChanged_Lambda(UpdateGrid)
			.OnEndSliderMovement_Lambda(SaveGrid)
			.OnValueCommitted_Lambda([SaveGrid](int32 InSize, ETextCommit::Type) { SaveGrid(InSize); })
		],
		LOCTEXT("GridSize", "Grid Size"), false, true, false,
		LOCTEXT("GridSizeTooltip", "Distance in centimeters between the ground grid lines.")));
	ViewSection.AddEntry(Skeleton);
	ViewSection.AddEntry(Collision);
	ViewSection.AddEntry(Weights);
	Menu.AddSection(TEXT("PartDisplay"), GeometryHeading).AddEntry(SoloPart);
}

void AssetAuthoringPreviewScene::DrawGrid(FPrimitiveDrawInterface& Draw, EAssetPreviewGrid GridType)
{
	const double GridSize = GetPreviewGridSize(GridType).Value;
	const int32 LineCount = FMath::CeilToInt(200.0 / GridSize);
	const double Extent = LineCount * GridSize;
	for (int32 Line = -LineCount; Line <= LineCount; ++Line)
	{
		const double Offset = Line * GridSize;
		Draw.DrawLine(FVector(Offset, -Extent, 0.0), FVector(Offset, Extent, 0.0), FLinearColor(0.25f, 0.35f, 0.45f), SDPG_World);
		Draw.DrawLine(FVector(-Extent, Offset, 0.0), FVector(Extent, Offset, 0.0), FLinearColor(0.25f, 0.35f, 0.45f), SDPG_World);
	}
	Draw.DrawPoint(FVector::ZeroVector, FLinearColor::White, 5.0f, SDPG_Foreground);
	Draw.DrawLine(FVector::ZeroVector, FVector(25.0, 0.0, 0.0), FLinearColor::Red, SDPG_Foreground, 2.0f);
	Draw.DrawLine(FVector::ZeroVector, FVector(0.0, 25.0, 0.0), FLinearColor::Green, SDPG_Foreground, 2.0f);
	Draw.DrawLine(FVector::ZeroVector, FVector(0.0, 0.0, 25.0), FLinearColor::Blue, SDPG_Foreground, 2.0f);
}

void AssetAuthoringPreviewScene::DrawCollisionBox(FPrimitiveDrawInterface& Draw, const FTransform& Transform, const FVector& Extent)
{
	DrawWireBox(&Draw, Transform.ToMatrixWithScale(), FBox(-Extent, Extent), FLinearColor::Green, SDPG_Foreground);
}

void AssetAuthoringPreviewScene::DrawSocket(FPrimitiveDrawInterface& Draw, const FTransform& Transform)
{
	Draw.DrawPoint(Transform.GetTranslation(), FLinearColor(1.f, 0.f, 1.f), 7.0f, SDPG_Foreground);
	Draw.DrawLine(Transform.GetTranslation(), Transform.TransformPosition(FVector(5.0, 0.0, 0.0)), FLinearColor::Red, SDPG_Foreground);
}

FLinearColor AssetAuthoringPreviewScene::GetWeightColor(float Weight)
{
	return FLinearColor::LerpUsingHSV(FLinearColor::Blue, FLinearColor::Red, FMath::Clamp(Weight, 0.0f, 1.0f));
}


TSharedRef<SWidget> AssetAuthoringPreviewScene::MakeViewportPanel(const TSharedRef<SWidget>& Viewport, TAttribute<FText> Summary)
{
	return SNew(SOverlay)
		+ SOverlay::Slot()[Viewport]
		+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Top).Padding(10, 42, 10, 0)
		[
			SNew(STextBlock).ColorAndOpacity(FLinearColor::White).ShadowColorAndOpacity(FLinearColor::Black)
				.ShadowOffset(FVector2D(1, 1)).AutoWrapText(true).Text(MoveTemp(Summary))
		];
}

TSharedRef<SWidget> AssetAuthoringPreviewScene::BuildCaptureMenu(const TSharedRef<FAssetPreviewCaptureOptions>& Options,
	TFunction<void(const FAssetPreviewCaptureOptions&)> Capture)
{
	FMenuBuilder Menu(true, nullptr);
	const auto AddChoice = [&Menu, Options](const FText& Label, auto Field, auto Value)
	{
		Menu.AddMenuEntry(Label, FText(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([Options, Field, Value] { Options.Get().*Field = Value; }),
				FCanExecuteAction(), FIsActionChecked::CreateLambda([Options, Field, Value] { return Options.Get().*Field == Value; })),
			NAME_None, EUserInterfaceActionType::RadioButton);
	};
	Menu.BeginSection(NAME_None, LOCTEXT("CaptureAngle", "Screenshot angle"));
	for (const TCHAR* Angle : {TEXT("Current"), TEXT("Front"), TEXT("Back"), TEXT("Left"), TEXT("Right"), TEXT("FrontLeft"), TEXT("FrontRight")})
	{
		AddChoice(FText::FromString(Angle), &FAssetPreviewCaptureOptions::Angle, Angle);
	}
	Menu.EndSection();
	Menu.BeginSection(NAME_None, LOCTEXT("CaptureBackground", "Background"));
	for (const TCHAR* Background : {TEXT("Light"), TEXT("Gray"), TEXT("Dark"), TEXT("Transparent")})
	{
		AddChoice(FText::FromString(Background), &FAssetPreviewCaptureOptions::Background, Background);
	}
	Menu.EndSection();
	Menu.BeginSection(NAME_None, LOCTEXT("CaptureScale", "Resolution"));
	for (const int32 Scale : {1, 2, 4})
	{
		AddChoice(FText::FromString(FString::Printf(TEXT("%dx"), Scale)), &FAssetPreviewCaptureOptions::Scale, Scale);
	}
	Menu.EndSection();
	Menu.AddMenuEntry(LOCTEXT("CaptureSubject", "Capture screenshot"), FText(), FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([Options, Capture = MoveTemp(Capture)] { Capture(*Options); })));
	return Menu.MakeWidget();
}

bool AssetAuthoringPreviewScene::SetLighting(FAdvancedPreviewScene& Scene, const FRotator& Direction, float LightIntensity, float SkyIntensity, FString& OutError)
{
	if (!Scene.DirectionalLight || !Scene.SkyLight)
	{
		OutError = TEXT("Preview lighting is unavailable.");
		return false;
	}
	if (Direction.ContainsNaN() || !FMath::IsFinite(LightIntensity) || !FMath::IsFinite(SkyIntensity) || LightIntensity < 0.0f || LightIntensity > 20.0f || SkyIntensity < 0.0f || SkyIntensity > 20.0f)
	{
		OutError = TEXT("Provide finite light direction and intensities between 0 and 20.");
		return false;
	}
	Scene.SetLightDirection(Direction);
	Scene.SetLightBrightness(LightIntensity);
	Scene.SetSkyBrightness(SkyIntensity);
	Scene.SkyLight->SetVisibility(SkyIntensity > 0.0f);
	return true;
}

bool AssetAuthoringPreviewScene::CaptureSubject(FEditorViewportClient& Client, FAdvancedPreviewScene& Scene,
	UPrimitiveComponent& Subject, const FBox& Bounds, TStrongObjectPtr<UTextureCube>& NeutralSky, int32 Scale,
	const FString& Angle, const FString& Background, const FString& Directory, FString& OutPath, FString& OutError)
{
	if (!Client.Viewport || !Scene.DirectionalLight || !Scene.SkyLight || !Bounds.IsValid)
	{
		OutError = TEXT("The preview is not ready or has no visible subject.");
		return false;
	}
	if (Scale != 1 && Scale != 2 && Scale != 4)
	{
		OutError = TEXT("Screenshot scale must be 1, 2 or 4.");
		return false;
	}
	const FIntPoint ViewSize = Client.Viewport->GetSizeXY();
	const int32 Width = ViewSize.X * Scale;
	const int32 Height = ViewSize.Y * Scale;
	if (Width < 64 || Height < 64 || Width > 8192 || Height > 8192 || int64(Width) * Height > 33554432)
	{
		OutError = TEXT("Screenshot dimensions must be at least 64 pixels, at most 8192 per side and at most 32 megapixels.");
		return false;
	}
	FColor BackgroundColor;
	if (Background == TEXT("Light")) BackgroundColor = FColor(235, 235, 235);
	else if (Background == TEXT("Gray")) BackgroundColor = FColor(145, 145, 145);
	else if (Background == TEXT("Dark")) BackgroundColor = FColor(52, 52, 52);
	else if (Background == TEXT("Transparent")) BackgroundColor = FColor::Transparent;
	else
	{
		OutError = TEXT("Background must be Light, Gray, Dark or Transparent.");
		return false;
	}
	FRotator Rotation = Client.GetViewRotation();
	FVector Location = Client.GetViewLocation();
	const bool bCurrent = Angle == TEXT("Current");
	if (!bCurrent)
	{
		float Yaw = 0.0f;
		if (Angle == TEXT("Front")) Yaw = -90.0f;
		else if (Angle == TEXT("Back")) Yaw = 90.0f;
		else if (Angle == TEXT("Left")) Yaw = 0.0f;
		else if (Angle == TEXT("Right")) Yaw = 180.0f;
		else if (Angle == TEXT("FrontLeft")) Yaw = -45.0f;
		else if (Angle == TEXT("FrontRight")) Yaw = -135.0f;
		else
		{
			OutError = TEXT("Unsupported screenshot angle.");
			return false;
		}
		Rotation = FRotator(0.0f, Yaw, 0.0f);
		const double Radius = Bounds.GetExtent().Size();
		const double Aspect = double(Width) / Height;
		const double HalfFov = FMath::DegreesToRadians(FMath::Clamp(double(Client.ViewFOV), 5.0, 150.0) * 0.5);
		const double Distance = Radius * (1.0 + 1.15 / (FMath::Tan(HalfFov) * FMath::Min(1.0, Aspect)));
		Location = Bounds.GetCenter() - Rotation.Vector() * Distance;
	}
	else if (Client.GetViewportType() != LVT_Perspective)
	{
		OutError = TEXT("Current-angle capture requires a perspective viewport; select a named angle for orthographic views.");
		return false;
	}
	if (FScreenshotRequest::IsScreenshotRequested() || GIsHighResScreenshot)
	{
		OutError = TEXT("Another screenshot is already in progress.");
		return false;
	}
	UTextureCube* const CaptureSky = AssetAuthoringPreviewScene::GetNeutralSky(NeutralSky);
	if (!CaptureSky)
	{
		OutError = TEXT("The neutral capture environment could not be created.");
		return false;
	}
	TGuardValue<bool> AxesGuard(Client.bDrawAxes, false);
	const bool bSavedModeWidgets = Client.EngineShowFlags.ModeWidgets;
	Client.EngineShowFlags.SetModeWidgets(false);
	const FVector SavedLocation = Client.GetViewLocation();
	const FRotator SavedRotation = Client.GetViewRotation();
	const FVector SavedLookAt = Client.GetLookAtLocation();
	const bool bSavedOrbit = Client.bUsingOrbitCamera;
	const ELevelViewportType SavedType = Client.GetViewportType();
	const FRotator SavedLightDirection = Scene.GetLightDirection();
	const float SavedLightIntensity = Scene.DirectionalLight->Intensity;
	const float SavedSkyIntensity = Scene.SkyLight->Intensity;
	UTextureCube* const SavedSky = Scene.SkyLight->Cubemap;
	const bool bSavedSkyVisible = Scene.SkyLight->IsVisible();
	if (bSavedOrbit)
	{
		Client.ToggleOrbitCamera(false);
		if (bCurrent)
		{
			Location = Client.GetViewLocation();
			Rotation = Client.GetViewRotation();
		}
	}
	Client.SetViewportType(LVT_Perspective);
	Client.SetViewLocation(Location);
	Client.SetViewRotation(Rotation);
	// Use a horizontal key aligned to the camera and a neutral hemispheric fill for the screenshot.
	Scene.SetLightDirection(FRotator(0.0f, Rotation.Yaw, 0.0f));
	Scene.SetLightBrightness(0.85f);
	Scene.SetSkyCubemap(CaptureSky);
	Scene.SetSkyBrightness(1.25f);
	Scene.SkyLight->SetVisibility(true);
	Scene.UpdateCaptureContents();
	TStrongObjectPtr<UTextureRenderTarget2D> MaskTarget(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
	MaskTarget->ClearColor = FLinearColor::Transparent;
	MaskTarget->InitCustomFormat(Width, Height, PF_FloatRGBA, false);
	MaskTarget->UpdateResourceImmediate(true);
	USceneCaptureComponent2D* MaskCapture = NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient);
	MaskCapture->TextureTarget = MaskTarget.Get();
	MaskCapture->CaptureSource = SCS_SceneColorHDR;
	MaskCapture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
	MaskCapture->bCaptureEveryFrame = false;
	MaskCapture->bCaptureOnMovement = false;
	MaskCapture->FOVAngle = Client.ViewFOV;
	MaskCapture->ShowFlags.SetAtmosphere(false);
	MaskCapture->ShowFlags.SetFog(false);
	MaskCapture->ShowFlags.SetTemporalAA(false);
	MaskCapture->ShowFlags.SetMotionBlur(false);
	Scene.AddComponent(MaskCapture, FTransform(Rotation, Location));
	MaskCapture->ShowOnlyComponent(&Subject);
	Scene.GetWorld()->SendAllEndOfFrameUpdates();
	FlushRenderingCommands();
	MaskCapture->CaptureScene();
	FlushRenderingCommands();
	TArray<FLinearColor> MaskPixels;
	FReadSurfaceDataFlags MaskReadFlags(RCM_MinMax);
	MaskReadFlags.SetLinearToGamma(false);
	const bool bMaskRead = MaskTarget->GameThread_GetRenderTargetResource()->ReadLinearColorPixels(MaskPixels, MaskReadFlags, FIntRect(0, 0, Width, Height));
	Scene.RemoveComponent(MaskCapture);
	FHighResScreenshotConfig& Config = GetHighResScreenshotConfig();
	const FIntRect SavedRegion = Config.CaptureRegion;
	const FIntRect SavedUnscaledRegion = Config.UnscaledCaptureRegion;
	const bool bSavedMask = Config.bMaskEnabled;
	const FString SavedFilename = Config.FilenameOverride;
	const uint32 SavedResolutionX = GScreenshotResolutionX;
	const uint32 SavedResolutionY = GScreenshotResolutionY;
	TArray<FColor> Pixels;
	int32 CapturedWidth = 0;
	int32 CapturedHeight = 0;
	const FDelegateHandle Handle = FScreenshotRequest::OnScreenshotCaptured().AddLambda([&Pixels, &CapturedWidth, &CapturedHeight](int32 InWidth, int32 InHeight, const TArray<FColor>& InPixels)
	{
		CapturedWidth = InWidth;
		CapturedHeight = InHeight;
		Pixels = InPixels;
	});
	const bool bConfigured = Config.SetResolution(Width, Height);
	if (bConfigured)
	{
		Config.SetMaskEnabled(false);
		const FString RawDir = Directory;
		IFileManager::Get().MakeDirectory(*RawDir, true);
		Config.SetFilename(FPaths::ConvertRelativePathToFull(RawDir / (TEXT("viewport-") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".png"))));
		if (Client.Viewport->TakeHighResScreenShot()) Client.Viewport->Draw();
	}
	FScreenshotRequest::OnScreenshotCaptured().Remove(Handle);
	Config.CaptureRegion = SavedRegion;
	Config.UnscaledCaptureRegion = SavedUnscaledRegion;
	Config.SetMaskEnabled(bSavedMask);
	Config.SetFilename(SavedFilename);
	GScreenshotResolutionX = SavedResolutionX;
	GScreenshotResolutionY = SavedResolutionY;
	GIsHighResScreenshot = false;
	Scene.SetLightDirection(SavedLightDirection);
	Scene.SetLightBrightness(SavedLightIntensity);
	Scene.SetSkyCubemap(SavedSky);
	Scene.SetSkyBrightness(SavedSkyIntensity);
	Scene.SkyLight->SetVisibility(bSavedSkyVisible);
	Scene.UpdateCaptureContents();
	Client.EngineShowFlags.SetModeWidgets(bSavedModeWidgets);
	Client.SetViewportType(SavedType);
	if (bSavedOrbit) Client.ToggleOrbitCamera(true);
	Client.SetViewLocation(SavedLocation);
	Client.SetViewRotation(SavedRotation);
	Client.SetLookAtLocation(SavedLookAt);
	Client.Invalidate();
	if (!bMaskRead || MaskPixels.Num() != Width * Height || CapturedWidth != Width || CapturedHeight != Height || Pixels.Num() != Width * Height)
	{
		OutError = TEXT("The editor viewport screenshot could not be captured at the requested size.");
		return false;
	}
	int32 MinX = Width;
	int32 MinY = Height;
	int32 MaxX = -1;
	int32 MaxY = -1;
	for (int32 Index = 0; Index < Pixels.Num(); ++Index)
	{
		FColor Pixel = Pixels[Index];
		const float Alpha = FMath::Clamp(1.0f - MaskPixels[Index].A, 0.0f, 1.0f);
		Pixel.A = FMath::RoundToInt(Alpha * 255.0f);
		if (Pixel.A > 0)
		{
			MinX = FMath::Min(MinX, Index % Width);
			MinY = FMath::Min(MinY, Index / Width);
			MaxX = FMath::Max(MaxX, Index % Width);
			MaxY = FMath::Max(MaxY, Index / Width);
		}
		if (Background != TEXT("Transparent"))
		{
			Pixel.R = FMath::RoundToInt(Pixel.R * Alpha + BackgroundColor.R * (1.0f - Alpha));
			Pixel.G = FMath::RoundToInt(Pixel.G * Alpha + BackgroundColor.G * (1.0f - Alpha));
			Pixel.B = FMath::RoundToInt(Pixel.B * Alpha + BackgroundColor.B * (1.0f - Alpha));
			Pixel.A = 255;
		}
		Pixels[Index] = Pixel;
	}
	if (MaxX < MinX || MaxY < MinY)
	{
		OutError = TEXT("The subject is outside the camera or has no visible pixels.");
		return false;
	}
	const int32 Padding = FMath::Max(1, FMath::CeilToInt(FMath::Max(MaxX - MinX + 1, MaxY - MinY + 1) * 0.06));
	MinX = FMath::Max(0, MinX - Padding);
	MinY = FMath::Max(0, MinY - Padding);
	MaxX = FMath::Min(Width - 1, MaxX + Padding);
	MaxY = FMath::Min(Height - 1, MaxY + Padding);
	const int32 CropWidth = MaxX - MinX + 1;
	const int32 CropHeight = MaxY - MinY + 1;
	TArray<FColor> Cropped;
	Cropped.Reserve(CropWidth * CropHeight);
	for (int32 Y = MinY; Y <= MaxY; ++Y) Cropped.Append(Pixels.GetData() + Y * Width + MinX, CropWidth);
	TArray64<uint8> Png;
	FImageUtils::PNGCompressImageArray(CropWidth, CropHeight, TArrayView64<const FColor>(Cropped.GetData(), Cropped.Num()), Png);
	IFileManager::Get().MakeDirectory(*Directory, true);
	OutPath = FPaths::ConvertRelativePathToFull(Directory / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".png")));
	if (Png.IsEmpty() || !FFileHelper::SaveArrayToFile(Png, *OutPath))
	{
		OutError = TEXT("Cannot encode or save the preview PNG.");
		return false;
	}
	return true;
}

#undef LOCTEXT_NAMESPACE

bool AssetAuthoringPreviewScene::ConfigureIconScene(FPreviewScene& Scene, TStrongObjectPtr<UTextureCube>& Environment, FString& Error)
{
	if (!GetNeutralSky(Environment))
	{
		Error = TEXT("Cannot create the neutral icon lighting environment.");
		return false;
	}
	Scene.SetSkyCubemap(Environment.Get());
	Scene.SetLightDirection(FRotator(-45.0, -45.0, 0.0));
	Scene.SetLightBrightness(2.0f);
	Scene.SetSkyBrightness(1.0f);
	return true;
}

USkeletalMeshComponent* AssetAuthoringPreviewScene::AddSkeletalIconSubject(FPreviewScene& Scene, USkeletalMesh& Mesh)
{
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	Component->bForceRefpose = true;
	Component->SetSkeletalMeshAsset(&Mesh);
	Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Scene.AddComponent(Component, FTransform::Identity);
	Component->RefreshBoneTransforms();
	Component->UpdateBounds();
	return Component;
}

bool AssetAuthoringPreviewScene::RenderIcon(FPreviewScene& Scene, TConstArrayView<UPrimitiveComponent*> Components,
	const FBox& Bounds, const FVoxelAssetThumbnailFraming& IconFraming, int32 Size, TArray<FColor>& Pixels, FString& Error)
{
	if (!Bounds.IsValid || Components.IsEmpty())
	{
		Error = TEXT("No visible geometry can be framed for the icon.");
		return false;
	}
	Pixels.Reset();
	TStrongObjectPtr<UTextureRenderTarget2D> Target(NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient));
	Target->ClearColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
	Target->InitCustomFormat(Size, Size, PF_FloatRGBA, false);
	Target->UpdateResourceImmediate(true);
	USceneCaptureComponent2D* Capture = NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient);
	Capture->TextureTarget = Target.Get();
	Capture->CaptureSource = SCS_SceneColorHDR;
	Capture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
	Capture->bCaptureEveryFrame = false;
	Capture->bCaptureOnMovement = false;
	Capture->ProjectionType = ECameraProjectionMode::Orthographic;
	Capture->bAutoCalculateOrthoPlanes = true;
	Capture->ShowFlags.SetAtmosphere(false);
	Capture->ShowFlags.SetFog(false);
	Capture->ShowFlags.SetTemporalAA(false);
	Capture->ShowFlags.SetMotionBlur(false);
	// Frame the same +Y-facing side shown by the editor's default perspective view.
	if (!FMath::IsFinite(IconFraming.DistanceScale) || !FMath::IsFinite(IconFraming.PitchOffset) ||
		!FMath::IsFinite(IconFraming.YawOffset) || (IconFraming.bUseCustomBounds &&
		(IconFraming.Center.ContainsNaN() || IconFraming.HalfExtent.ContainsNaN() || IconFraming.HalfExtent.GetMin() <= 0.0)))
	{
		Error = TEXT("Invalid icon framing settings.");
		return false;
	}
	FRotator Rotation = EditorViewportDefs::DefaultPerspectiveViewRotation;
	Rotation.Pitch = FMath::Clamp(Rotation.Pitch + IconFraming.PitchOffset, -89.9, 89.9);
	Rotation.Yaw += IconFraming.YawOffset;
	const FRotationMatrix Basis(Rotation);
	const FVector Extent = IconFraming.bUseCustomBounds ? IconFraming.HalfExtent : Bounds.GetExtent();
	const FVector Center = IconFraming.bUseCustomBounds ? IconFraming.Center : Bounds.GetCenter();
	const FVector Right = Basis.GetScaledAxis(EAxis::Y).GetAbs();
	const FVector Up = Basis.GetScaledAxis(EAxis::Z).GetAbs();
	Capture->OrthoWidth = static_cast<float>(2.3 * FMath::Clamp(IconFraming.DistanceScale, 0.05f, 10.0f) * FMath::Max(FVector::DotProduct(Extent, Right), FVector::DotProduct(Extent, Up)));
	Capture->OrthoWidth = FMath::Max(Capture->OrthoWidth, 1.0f);
	const FVector Location = Center - Rotation.Vector() * (Bounds.GetExtent().Size() * 3.0 + 100.0);
	Scene.AddComponent(Capture, FTransform(Rotation, Location));
	for (UPrimitiveComponent* Component : Components)
	{
		for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
		{
			if (UMaterialInterface* Material = Component->GetMaterial(Index)) Material->EnsureIsComplete();
		}
		Capture->ShowOnlyComponent(Component);
	}
	Scene.UpdateCaptureContents();
	Capture->CaptureScene();
	FlushRenderingCommands();
	TArray<FLinearColor> LinearPixels;
	FReadSurfaceDataFlags ReadFlags(RCM_MinMax);
	ReadFlags.SetLinearToGamma(false);
	if (!Target->GameThread_GetRenderTargetResource()->ReadLinearColorPixels(LinearPixels, ReadFlags, FIntRect(0, 0, Size, Size)) || LinearPixels.Num() != Size * Size)
	{
		Error = TEXT("Cannot read the icon capture.");
		return false;
	}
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
			Pixel.R = 0;
			Pixel.G = 0;
			Pixel.B = 0;
		}
		VisiblePixels += Pixel.A > 0 ? 1 : 0;
		Pixels.Add(Pixel);
	}
	if (VisiblePixels == 0)
	{
		float MinAlpha = 1.f;
		float MaxAlpha = 0.f;
		float MaxColor = 0.f;
		for (const FLinearColor& Pixel : LinearPixels)
		{
			MinAlpha = FMath::Min(MinAlpha, Pixel.A);
			MaxAlpha = FMath::Max(MaxAlpha, Pixel.A);
			MaxColor = FMath::Max(MaxColor, FMath::Max3(Pixel.R, Pixel.G, Pixel.B));
		}
		int32 RenderStates = 0;
		int32 SceneProxies = 0;
		for (const UPrimitiveComponent* Component : Components)
		{
			RenderStates += Component->IsRenderStateCreated() ? 1 : 0;
			SceneProxies += Component->GetSceneProxy() ? 1 : 0;
		}
		Error = FString::Printf(TEXT("The icon capture is empty (alpha %.3f..%.3f, max RGB %.3f, render states %d/%d, proxies %d/%d, capture registered %d, visible %d, scene %d, rendering %d, frame %llu, feature level %d)."), MinAlpha, MaxAlpha, MaxColor, RenderStates, Components.Num(), SceneProxies, Components.Num(), Capture->IsRegistered() ? 1 : 0, Capture->IsVisible() ? 1 : 0, Capture->GetWorld() && Capture->GetWorld()->Scene ? 1 : 0, Capture->ShowFlags.Rendering ? 1 : 0, GFrameCounter, int32(Scene.GetWorld()->GetFeatureLevel()));
		return false;
	}
	return true;
}

void AssetAuthoringPreviewScene::InitializeIconTexture(UTexture2D& Texture, int32 Size, TConstArrayView<FColor> Pixels)
{
	Texture.Source.Init(Size, Size, 1, 1, TSF_BGRA8, reinterpret_cast<const uint8*>(Pixels.GetData()));
	Texture.SRGB = true;
	Texture.LODGroup = TEXTUREGROUP_UI;
	Texture.CompressionSettings = TC_Default;
	Texture.MipGenSettings = TMGS_NoMipmaps;
	Texture.NeverStream = true;
}
