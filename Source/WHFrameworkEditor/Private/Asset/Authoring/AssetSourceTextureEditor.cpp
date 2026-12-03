#include "Asset/Authoring/AssetSourceTextureEditor.h"

#include "Asset/Authoring/AssetSourceTexture.h"
#include "Engine/Texture2D.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

bool AssetSourceTextureEditor::ReadImageFile(const FString& Filename, FAssetSourceTexture& OutTexture, FString& OutError)
{
	FImage Image;
	const FString Extension = FPaths::GetExtension(Filename).ToLower();
	if ((Extension != TEXT("png") && Extension != TEXT("jpg") && Extension != TEXT("jpeg")) ||
		!FImageUtils::LoadImage(*Filename, Image) || Image.NumSlices != 1 || Image.SizeX <= 0 || Image.SizeY <= 0 ||
		static_cast<int64>(Image.SizeX) * Image.SizeY > MAX_int32 / sizeof(FColor))
	{
		OutError = NSLOCTEXT("AssetSourceTexture", "UnreadableImage", "Could not read the PNG or JPEG image.").ToString();
		return false;
	}

	Image.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	FAssetSourceTexture Source;
	Source.Name = FName(*FPaths::GetBaseFilename(Filename));
	Source.Width = Image.SizeX;
	Source.Height = Image.SizeY;
	Source.Format = TSF_BGRA8;
	Source.Pixels.Append(Image.RawData.GetData(), static_cast<int32>(Image.RawData.Num()));
	OutTexture = MoveTemp(Source);
	return true;
}

bool AssetSourceTextureEditor::Initialize(const FAssetSourceTexture& Source, UTexture2D& Texture, FString& OutError)
{
	const int32 BytesPerPixel = FTextureSource::GetBytesPerPixel(Source.Format);
	const int64 PixelCount = static_cast<int64>(Source.Width) * Source.Height;
	if (Source.Width <= 0 || Source.Height <= 0 || BytesPerPixel <= 0 ||
		PixelCount != Source.Pixels.Num() / BytesPerPixel || Source.Pixels.Num() % BytesPerPixel != 0)
	{
		OutError = FText::Format(NSLOCTEXT("AssetSourceTexture", "InvalidPixels", "Image {0} has invalid source pixels."),
			FText::FromName(Source.Name)).ToString();
		return false;
	}

	Texture.SRGB = Source.bSRGB;
	Texture.CompressionSettings = Source.Compression;
	Texture.Source.Init(Source.Width, Source.Height, 1, 1, Source.Format, Source.Pixels.GetData());
	Texture.PostEditChange();
	return true;
}

UTexture2D* AssetSourceTextureEditor::CreatePreview(const FAssetSourceTexture& Source, FString& OutError)
{
	UTexture2D* Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
	return Initialize(Source, *Texture, OutError) ? Texture : nullptr;
}
