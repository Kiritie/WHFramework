#include "VoxelAssetBuildMeshUpdate.h"

#include "Engine/Texture2D.h"

namespace VoxelTextureBuildPrivate
{
	bool CopyIcon(UTexture2D& Target, UTexture2D& Source, FString& OutError)
	{
		OutError.Reset();
		const int64 Width = Source.Source.GetSizeX();
		const int64 Height = Source.Source.GetSizeY();
		if (&Target == &Source || Width < 1 || Height < 1 || Width > 4096 || Height > 4096 ||
			Source.Source.GetNumBlocks() != 1 || Source.Source.GetNumLayers() != 1 || Source.Source.GetNumSlices() != 1 ||
			Source.Source.GetNumMips() != 1 || Source.Source.GetFormat() != TSF_BGRA8)
		{
			OutError = TEXT("The icon source must be a separate bounded BGRA8 image with one layer and one mip.");
			return false;
		}
		TArray64<uint8> Pixels;
		if (!Source.Source.GetMipData(Pixels, 0) || Pixels.Num() != Width * Height * 4)
		{
			OutError = TEXT("Cannot read the generated icon pixels.");
			return false;
		}
		Target.Modify();
		Target.PreEditChange(nullptr);
		Target.Source.Init(static_cast<int32>(Width), static_cast<int32>(Height), 1, 1, TSF_BGRA8, Pixels.GetData());
		Target.SRGB = Source.SRGB;
		Target.LODGroup = Source.LODGroup;
		Target.CompressionSettings = Source.CompressionSettings;
		Target.MipGenSettings = Source.MipGenSettings;
		Target.NeverStream = Source.NeverStream;
		// The target's import data continues to identify its existing PNG; the
		// encompassing commit must replace that file together with the package.
		Target.PostEditChange();
		return true;
	}
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBuildIconCopyTest, "WHFramework.VoxelAsset.Build.IconUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBuildIconCopyTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UTexture2D> Source(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UTexture2D> Target(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
	const uint8 Pixels[] = {1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255, 10, 11, 12, 255};
	Source->PreEditChange(nullptr);
	Source->Source.Init(2, 2, 1, 1, TSF_BGRA8, Pixels);
	Source->PostEditChange();
	FString Error;
	if (!TestTrue(TEXT("The staged icon updates the existing texture"), VoxelTextureBuildPrivate::CopyIcon(*Target.Get(), *Source.Get(), Error))) return false;
	TArray64<uint8> Copied;
	TestTrue(TEXT("The copied source pixels can be read"), Target->Source.GetMipData(Copied, 0));
	TestTrue(TEXT("The copied source pixels match"), Copied.Num() == UE_ARRAY_COUNT(Pixels) && FMemory::Memcmp(Copied.GetData(), Pixels, sizeof(Pixels)) == 0);
	TestFalse(TEXT("A texture cannot overwrite itself"), VoxelTextureBuildPrivate::CopyIcon(*Target.Get(), *Target.Get(), Error));
	return true;
}
#endif
