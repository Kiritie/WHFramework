#pragma once

#include "Brushes/SlateColorBrush.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SCompoundWidget.h"

class FAssetThumbnail;
class SBox;
class SImage;
class UTexture2D;
struct FAssetSourceTexture;

class SAssetSourceImagePreview final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetSourceImagePreview) : _ShowDescription(true) {}
		SLATE_ARGUMENT(bool, ShowDescription)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetImage(const FAssetSourceTexture* SourceImage, TOptional<FLinearColor> MaterialColor = {},
		const FSoftObjectPath& MaterialPath = {}, UTexture2D* ExternalTexture = nullptr);
	FText GetDescription() const { return Description; }

private:
	TStrongObjectPtr<UTexture2D> Texture;
	TSharedPtr<FAssetThumbnail> MaterialThumbnail;
	TSharedPtr<SBox> ThumbnailContent;
	TSharedPtr<SImage> Thumbnail;
	FSlateBrush Brush;
	FSlateColorBrush Swatch{FLinearColor::White};
	FText Description;
};
