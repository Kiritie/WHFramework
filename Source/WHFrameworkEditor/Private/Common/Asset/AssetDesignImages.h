#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Misc/Paths.h"

namespace UE::WHFramework::AssetDesignImages
{
	inline constexpr TCHAR OutputDescriptions[] = TEXT("Front\nLeft\nRight\nBack");

	template <typename SettingsType>
	struct TDirection
	{
		const TCHAR* Key;
		FText Label;
		FFilePath SettingsType::* Path;
	};

	template <typename SettingsType>
	inline const TDirection<SettingsType> Directions[] =
	{
		{TEXT("front"), NSLOCTEXT("AssetDesignImages", "Front", "Front"), &SettingsType::Front},
		{TEXT("left"), NSLOCTEXT("AssetDesignImages", "Left", "Left"), &SettingsType::Left},
		{TEXT("right"), NSLOCTEXT("AssetDesignImages", "Right", "Right"), &SettingsType::Right},
		{TEXT("back"), NSLOCTEXT("AssetDesignImages", "Back", "Back"), &SettingsType::Back}
	};

	template <typename SettingsType>
	TArray<FString> GetPaths(const SettingsType& InSettings)
	{
		TArray<FString> Paths;
		for (const TDirection<SettingsType>& Direction : Directions<SettingsType>)
		{
			Paths.Add((InSettings.*Direction.Path).FilePath);
		}
		return Paths;
	}

	template <typename SettingsType>
	void SetGeneratedPaths(SettingsType& InOutSettings, const TArray<FString>& InFiles)
	{
		const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
		const int32 Count = FMath::Min(InFiles.Num(), static_cast<int32>(UE_ARRAY_COUNT(Directions<SettingsType>)));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			FString& Path = (InOutSettings.*Directions<SettingsType>[Index].Path).FilePath;
			Path = InFiles[Index];
			if (FPaths::IsUnderDirectory(Path, ProjectDirectory))
			{
				FPaths::MakePathRelativeTo(Path, *ProjectDirectory);
			}
		}
	}
}
