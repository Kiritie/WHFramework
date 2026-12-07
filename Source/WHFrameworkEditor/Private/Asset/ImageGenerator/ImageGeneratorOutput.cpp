#include "Asset/ImageGenerator/ImageGeneratorOutput.h"

#include "Asset/Creator/AssetBuildFiles.h"
#include "AssetImportTask.h"
#include "AssetToolsModule.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "IImageWrapperModule.h"
#include "Math/IntRect.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ObjectTools.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "ImageGeneratorOutput"

namespace
{
	bool ImageGeneratorTexturePackageExists(const FString& InPackage)
	{
		return FindPackage(nullptr, *InPackage) || FPackageName::DoesPackageExist(InPackage);
	}

	bool FormatGeneratedImage(IImageWrapperModule& InWrapper, const TArray<uint8>& InPng,
		const FImageGeneratorOptions& InOptions, TArray64<uint8>& OutPng, FText& OutError)
	{
		FImage Image;
		if (!InWrapper.DecompressImage(InPng.GetData(), InPng.Num(), Image))
		{
			OutError = LOCTEXT("DecodeFailed", "The generated PNG could not be decoded.");
			return false;
		}
		const FIntPoint Size = InOptions.Size == FIntPoint::ZeroValue ? FIntPoint(Image.SizeX, Image.SizeY) : InOptions.Size;
		const FIntPoint Interior = Size - FIntPoint(2 * InOptions.Margin, 2 * InOptions.Margin);
		if (Interior.X <= 0 || Interior.Y <= 0)
		{
			OutError = LOCTEXT("MarginExceedsImage", "The generated canvas is too small for the requested margin.");
			return false;
		}

		FImage Linear;
		Image.CopyTo(Linear, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		FIntRect Bounds(0, 0, Image.SizeX, Image.SizeY);
		if (InOptions.bTransparent)
		{
			Bounds = FIntRect(Image.SizeX, Image.SizeY, 0, 0);
			bool bHasBackground = false;
			const TArrayView64<const FLinearColor> Pixels = Linear.AsRGBA32F();
			for (int32 Y = 0; Y < Image.SizeY; ++Y)
			{
				for (int32 X = 0; X < Image.SizeX; ++X)
				{
					const float Alpha = Pixels[int64(Y) * Image.SizeX + X].A;
					bHasBackground |= Alpha <= 0.0f;
					if (Alpha > 0.0f)
					{
						Bounds.Min = Bounds.Min.ComponentMin(FIntPoint(X, Y));
						Bounds.Max = Bounds.Max.ComponentMax(FIntPoint(X + 1, Y + 1));
					}
				}
			}
			if (!bHasBackground || Bounds.Width() <= 0 || Bounds.Height() <= 0)
			{
				OutError = LOCTEXT("NoTransparentSubject", "The model did not return a visible subject on a transparent background.");
				return false;
			}
		}

		FImage Crop(Bounds.Width(), Bounds.Height(), ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		for (int32 Row = 0; Row < Crop.SizeY; ++Row)
		{
			FMemory::Memcpy(Crop.GetPixelPointer(0, Row), Linear.GetPixelPointer(Bounds.Min.X, Bounds.Min.Y + Row),
				int64(Crop.SizeX) * sizeof(FLinearColor));
		}
		// 按预乘 Alpha 缩放，避免透明像素的颜色污染主体边缘。
		for (FLinearColor& Pixel : Crop.AsRGBA32F())
		{
			Pixel.R *= Pixel.A;
			Pixel.G *= Pixel.A;
			Pixel.B *= Pixel.A;
		}
		const double Scale = FMath::Min(double(Interior.X) / Crop.SizeX, double(Interior.Y) / Crop.SizeY);
		const FIntPoint Fit(FMath::Clamp(FMath::RoundToInt(Crop.SizeX * Scale), 1, Interior.X),
			FMath::Clamp(FMath::RoundToInt(Crop.SizeY * Scale), 1, Interior.Y));
		FImage Resized;
		Crop.ResizeTo(Resized, Fit.X, Fit.Y, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		FImage Canvas(Size.X, Size.Y, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
		FMemory::Memzero(Canvas.RawData.GetData(), Canvas.RawData.Num());
		const FIntPoint Offset = (Size - Fit) / 2;
		const TArrayView64<const FLinearColor> Pixels = Resized.AsRGBA32F();
		TArrayView64<FColor> CanvasPixels = Canvas.AsBGRA8();
		for (int32 Y = 0; Y < Fit.Y; ++Y)
		{
			for (int32 X = 0; X < Fit.X; ++X)
			{
				FLinearColor Pixel = Pixels[int64(Y) * Fit.X + X];
				if (Pixel.A > UE_SMALL_NUMBER)
				{
					Pixel.R /= Pixel.A;
					Pixel.G /= Pixel.A;
					Pixel.B /= Pixel.A;
					CanvasPixels[int64(Y + Offset.Y) * Size.X + X + Offset.X] = Pixel.ToFColorSRGB();
				}
			}
		}
		if (!InWrapper.CompressImage(OutPng, EImageFormat::PNG, Canvas))
		{
			OutError = LOCTEXT("EncodeFailed", "The resized image could not be encoded as PNG.");
			return false;
		}
		return true;
	}
}

bool FImageGeneratorOptions::Validate(FText& OutError) const
{
	if (Size != FIntPoint::ZeroValue && (Size.X < 1 || Size.Y < 1 || Size.X > 4096 || Size.Y > 4096))
	{
		OutError = LOCTEXT("InvalidCanvas", "Set both output dimensions to 0 for model size, or set both between 1 and 4096 pixels.");
		return false;
	}
	if (Margin < 0 || Margin > 2047 || (Size != FIntPoint::ZeroValue && FMath::Min(Size.X, Size.Y) <= 2 * Margin))
	{
		OutError = LOCTEXT("InvalidMargin", "The margin must leave space for the image between opposite edges.");
		return false;
	}
	return true;
}

FString FImageGeneratorOptions::BuildPrompt(const FString& InPrompt) const
{
	FString Prompt = InPrompt;
	if (bTransparent)
	{
		Prompt += TEXT("\nUse a transparent background around the subject.");
	}
	if (Margin > 0)
	{
		Prompt += TEXT("\nKeep the complete subject inside the canvas with clear space around its silhouette.");
	}
	return Prompt;
}

bool FImageGeneratorOutput::Resolve(const FString& InDirectory, const FString& InContentFolder, const FString& InName,
	bool bInUniqueName, FText& OutError)
{
	Filename.Reset();
	TexturePackage.Reset();

	FString Name = InName.TrimStartAndEnd();
	Name.RemoveFromEnd(TEXT(".png"));
	if (Name.IsEmpty() || Name.Contains(TEXT(".")) || Name != ObjectTools::SanitizeObjectName(Name) || !FPaths::ValidatePath(Name))
	{
		OutError = LOCTEXT("InvalidName", "Enter a valid image name using letters, numbers, or underscores.");
		return false;
	}

	FString Directory = InDirectory.TrimStartAndEnd();
	FPaths::NormalizeDirectoryName(Directory);
	if (Directory.IsEmpty() || FPaths::IsRelative(Directory) || !FPaths::ValidatePath(Directory, &OutError))
	{
		if (OutError.IsEmpty())
		{
			OutError = LOCTEXT("InvalidDirectory", "Choose an absolute folder for the PNG file.");
		}
		return false;
	}

	FString ContentFolder = InContentFolder.TrimStartAndEnd();
	ContentFolder.RemoveFromEnd(TEXT("/"));
	for (int32 Index = 0; ; ++Index)
	{
		const FString OutputName = Index == 0 ? Name : FString::Printf(TEXT("%s_%02d"), *Name, Index + 1);
		Filename = Directory / (OutputName + TEXT(".png"));
		if (!ContentFolder.IsEmpty())
		{
			const FString TextureName = OutputName.StartsWith(TEXT("T_"), ESearchCase::CaseSensitive) ? OutputName : TEXT("T_") + OutputName;
			TexturePackage = ContentFolder / TextureName;
			if (!FPackageName::IsValidLongPackageName(TexturePackage, false, &OutError))
			{
				return false;
			}
		}
		const bool bFileExists = IFileManager::Get().FileExists(*Filename);
		const bool bPackageExists = !TexturePackage.IsEmpty() && ImageGeneratorTexturePackageExists(TexturePackage);
		if (!bFileExists && !bPackageExists)
		{
			return true;
		}
		if (!bInUniqueName)
		{
			OutError = FText::Format(LOCTEXT("OutputExists", "An output already exists at {0}."), FText::FromString(bFileExists ? Filename : TexturePackage));
			return false;
		}
	}
}

FText FImageGeneratorOutput::Save(const TArray<uint8>& InPng, const FImageGeneratorOptions& InOptions, FString& OutFilename,
	FSoftObjectPath& OutTexture) const
{
	IImageWrapperModule& ImageWrapper = FModuleManager::LoadModuleChecked<IImageWrapperModule>("ImageWrapper");
	if (ImageWrapper.DetectImageFormat(InPng.GetData(), InPng.Num()) != EImageFormat::PNG)
	{
		return LOCTEXT("InvalidPng", "The service response is not a PNG image.");
	}
	TArray64<uint8> Formatted;
	if (InOptions.Size != FIntPoint::ZeroValue || InOptions.Margin > 0 || InOptions.bTransparent)
	{
		FText Error;
		if (!FormatGeneratedImage(ImageWrapper, InPng, InOptions, Formatted, Error))
		{
			return Error;
		}
	}
	const TArrayView64<const uint8> Data = Formatted.IsEmpty() ? TArrayView64<const uint8>(InPng) : TArrayView64<const uint8>(Formatted);

	IFileManager& Files = IFileManager::Get();
	const FString Staging = Filename + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
	const bool bSaved = Files.MakeDirectory(*FPaths::GetPath(Filename), true) &&
		FFileHelper::SaveArrayToFile(Data, *Staging, &Files) &&
		Files.Move(*Filename, *Staging, false, false, false, true);
	Files.Delete(*Staging, false, false, true);
	const FText FileText = FText::FromString(Filename);
	if (!bSaved)
	{
		return FText::Format(LOCTEXT("SaveFileFailed", "Could not save the PNG to {0}."), FileText);
	}
	OutFilename = Filename;
	if (TexturePackage.IsEmpty())
	{
		return FText::Format(LOCTEXT("FileSaved", "Saved PNG to {0}."), FileText);
	}
	if (ImageGeneratorTexturePackageExists(TexturePackage))
	{
		return FText::Format(LOCTEXT("ImportConflict", "Saved PNG to {0}. A package now exists at {1}."),
			FileText, FText::FromString(TexturePackage));
	}

	TStrongObjectPtr<UAssetImportTask> Task(NewObject<UAssetImportTask>(GetTransientPackage()));
	Task->Filename = Filename;
	Task->DestinationPath = FPackageName::GetLongPackagePath(TexturePackage);
	Task->DestinationName = FPackageName::GetShortName(TexturePackage);
	Task->bAutomated = true;
	Task->bAsync = false;
	Task->bReplaceExisting = false;
	Task->bSave = false;
	FAssetToolsModule::GetModule().Get().ImportAssetTasks({Task.Get()});

	for (UObject* Object : Task->GetObjects())
	{
		UTexture2D* Texture = Cast<UTexture2D>(Object);
		if (Texture && Texture->GetOutermost()->GetName() == TexturePackage)
		{
			const bool bUI = InOptions.TextureUsage == EImageGeneratorTextureUsage::UI;
			Texture->SRGB = true;
			Texture->CompressionSettings = bUI ? TC_EditorIcon : TC_Default;
			Texture->LODGroup = bUI ? TEXTUREGROUP_UI : TEXTUREGROUP_World;
			Texture->MipGenSettings = bUI ? TMGS_NoMipmaps : TMGS_FromTextureGroup;
			Texture->NeverStream = bUI;
			Texture->PostEditChange();
			FString SaveError;
			if (!FAssetBuildFiles::Save(Texture, SaveError))
			{
				return FText::Format(LOCTEXT("SaveTextureFailed", "Saved PNG to {0}. The imported texture is unsaved. {1}"),
					FileText, FText::FromString(SaveError));
			}
			OutTexture = FSoftObjectPath(Texture);
			return FText::Format(LOCTEXT("TextureSaved", "Saved PNG to {0} and imported {1}."), FileText, FText::FromString(Texture->GetPathName()));
		}
	}
	return FText::Format(LOCTEXT("ImportFailed", "Saved PNG to {0}. UE could not import it as a texture at {1}."),
		FileText, FText::FromString(TexturePackage));
}

bool FImageGeneratorOutput::SplitSheet(const TArray<uint8>& InPng, FIntPoint InGrid, int32 InCount,
	TArray<TArray<uint8>>& OutTiles, FIntPoint& OutTileSize, FText& OutError)
{
	IImageWrapperModule& Wrapper = FModuleManager::LoadModuleChecked<IImageWrapperModule>("ImageWrapper");
	FImage Sheet;
	if (InGrid.X < 1 || InGrid.Y < 1 || InCount < 1 || InCount > InGrid.X * InGrid.Y ||
		!Wrapper.DecompressImage(InPng.GetData(), InPng.Num(), Sheet) || Sheet.NumSlices != 1 ||
		Sheet.SizeX < InGrid.X || Sheet.SizeY < InGrid.Y)
	{
		OutError = LOCTEXT("InvalidSheet", "The response could not be split into the requested grid.");
		return false;
	}
	Sheet.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::sRGB);
	OutTileSize = FIntPoint(Sheet.SizeX / InGrid.X, Sheet.SizeY / InGrid.Y);
	const FIntPoint Offset((Sheet.SizeX % InGrid.X) / 2, (Sheet.SizeY % InGrid.Y) / 2);
	FImage Tile(OutTileSize.X, OutTileSize.Y, Sheet.Format, Sheet.GammaSpace);
	OutTiles.Reset(InCount);
	for (int32 Index = 0; Index < InCount; ++Index)
	{
		const int32 X = Offset.X + (Index % InGrid.X) * Tile.SizeX;
		const int32 Y = Offset.Y + (Index / InGrid.X) * Tile.SizeY;
		for (int32 Row = 0; Row < Tile.SizeY; ++Row)
		{
			FMemory::Memcpy(Tile.GetPixelPointer(0, Row), Sheet.GetPixelPointer(X, Y + Row), int64(Tile.SizeX) * sizeof(FColor));
		}
		TArray64<uint8> Encoded;
		if (!Wrapper.CompressImage(Encoded, EImageFormat::PNG, Tile) || Encoded.Num() > MAX_int32)
		{
			OutTiles.Reset();
			OutError = LOCTEXT("TileEncodeFailed", "A grid image could not be encoded as PNG.");
			return false;
		}
		OutTiles.AddDefaulted_GetRef().Append(Encoded.GetData(), static_cast<int32>(Encoded.Num()));
	}
	return true;
}

#undef LOCTEXT_NAMESPACE
