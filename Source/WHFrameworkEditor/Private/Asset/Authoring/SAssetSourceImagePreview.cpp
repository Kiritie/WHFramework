#include "Asset/Authoring/SAssetSourceImagePreview.h"

#include "Asset/Authoring/AssetSourceTexture.h"
#include "Asset/Authoring/AssetSourceTextureEditor.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetThumbnail.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Engine/Texture2D.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetSourceImagePreview"

void SAssetSourceImagePreview::Construct(const FArguments& InArgs)
{
	Brush.DrawAs = ESlateBrushDrawType::Image;
	Swatch.SetImageSize(FVector2D(144.0, 64.0));
	const bool bShowDescription = InArgs._ShowDescription;
	static const FSlateRoundedBoxBrush PreviewBackground(FStyleColors::Recessed, 4.0f, FStyleColors::Panel, 1.0f);
	ChildSlot.Padding(4.0f)
	[
		SNew(SOverlay)
		+ SOverlay::Slot()
		[
			SNew(SBorder).BorderImage(&PreviewBackground).Padding(4.0f)
			[
				SNew(SScaleBox)
				.Stretch(EStretch::ScaleToFit)
				[
					SAssignNew(ThumbnailContent, SBox)
					[SAssignNew(Thumbnail, SImage)]
				]
			]
		]
		+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top).Padding(4.0f)
		[
			SNew(SBorder)
			.Visibility_Lambda([this, bShowDescription]
			{
				return bShowDescription && !Description.IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
			})
			.BorderImage(FCoreStyle::Get().GetBrush(TEXT("WhiteBrush")))
			.BorderBackgroundColor(FLinearColor(0.0f, 0.0f, 0.0f, 0.78f))
			.Padding(FMargin(6.0f, 3.0f))
			[
				SNew(STextBlock).Text_Lambda([this] { return Description; })
				.ColorAndOpacity(FLinearColor::White).AutoWrapText(true).Justification(ETextJustify::Right)
			]
		]
	];
}

void SAssetSourceImagePreview::SetImage(const FAssetSourceTexture* SourceImage, TOptional<FLinearColor> MaterialColor, const FSoftObjectPath& MaterialPath, UTexture2D* ExternalTexture)
{
	ThumbnailContent->SetContent(Thumbnail.ToSharedRef());
	MaterialThumbnail.Reset();
	Thumbnail->SetImage(nullptr);
	Brush.SetResourceObject(nullptr);
	Texture.Reset();
	Description = FText::GetEmpty();
	if (MaterialPath.IsValid())
	{
		if (UThumbnailManager* ThumbnailManager = UThumbnailManager::TryGet())
		{
			const FAssetData Material = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(MaterialPath);
			if (Material.IsValid())
			{
				MaterialThumbnail = MakeShared<FAssetThumbnail>(Material, 128, 128, ThumbnailManager->GetSharedThumbnailPool());
				FAssetThumbnailConfig Config;
				Config.ThumbnailLabel = EThumbnailLabel::NoLabel;
				ThumbnailContent->SetContent(SNew(SBox).WidthOverride(128.0f).HeightOverride(128.0f)
					[MaterialThumbnail->MakeThumbnailWidget(Config)]);
				Invalidate(EInvalidateWidgetReason::Layout);
				return;
			}
		}
	}
	if (SourceImage || ExternalTexture)
	{
		FString Error;
		Texture.Reset(ExternalTexture ? ExternalTexture : AssetSourceTextureEditor::CreatePreview(*SourceImage, Error));
		if (Texture.IsValid())
		{
			Brush.SetResourceObject(Texture.Get());
			constexpr double PreviewExtent = 256.0;
			const FIntPoint Size = SourceImage ? FIntPoint(SourceImage->Width, SourceImage->Height) : FIntPoint(Texture->GetSizeX(), Texture->GetSizeY());
			const FVector2D PixelSize(FMath::Max(Size.X, 1), FMath::Max(Size.Y, 1));
			Brush.SetImageSize(PixelSize * FMath::Min(1.0, PreviewExtent / PixelSize.GetMax()));
			Thumbnail->SetImage(&Brush);
			Description = FText::Format(LOCTEXT("ImageDimensions", "{0} × {1} px"),
				FText::AsNumber(Size.X), FText::AsNumber(Size.Y));
		}
		else
		{
			Description = FText::FromString(Error);
		}
	}
	if (!Texture.IsValid() && MaterialColor)
	{
		Swatch.TintColor = FSlateColor(MaterialColor.GetValue());
		Thumbnail->SetImage(&Swatch);
	}
	Invalidate(EInvalidateWidgetReason::Layout);
}

#undef LOCTEXT_NAMESPACE
