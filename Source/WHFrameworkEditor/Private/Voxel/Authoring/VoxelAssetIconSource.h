#pragma once

#include "CoreMinimal.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"

// 构建记录使用挂载点和源身份定位图标；生成的 PNG 是工程 Saved 下的临时文件。
namespace VoxelAssetIconSource
{
	inline bool Resolve(const FString& SourcePath, FString& OutFilename)
	{
		OutFilename.Reset();
		if (!SourcePath.StartsWith(TEXT("/")) || SourcePath.Contains(TEXT("..")) || SourcePath.Contains(TEXT(":")) ||
			!FPaths::GetExtension(SourcePath).Equals(TEXT("png"), ESearchCase::IgnoreCase))
		{
			return false;
		}
		FGuid FileId;
		FGuid SourceId;
		const FString SourceDirectory = FPaths::GetPath(SourcePath);
		if (!FGuid::ParseExact(FPaths::GetBaseFilename(SourcePath), EGuidFormats::Digits, FileId) || !FileId.IsValid() ||
			!FGuid::ParseExact(FPaths::GetCleanFilename(SourceDirectory), EGuidFormats::Digits, SourceId) || !SourceId.IsValid() ||
			!SourceDirectory.Contains(TEXT("/__ExternalAsset__/Voxels/")))
		{
			return false;
		}
		FString ContentFilename;
		if (!FPackageName::TryConvertLongPackageNameToFilename(FPaths::ChangeExtension(SourcePath, TEXT("")), ContentFilename, TEXT(".png")))
		{
			return false;
		}
		const FString ContentDirectory = FPaths::GetPath(FPaths::GetPath(FPaths::GetPath(FPaths::GetPath(ContentFilename))));
		if (!FPaths::GetCleanFilename(ContentDirectory).Equals(TEXT("Content"), ESearchCase::IgnoreCase))
		{
			return false;
		}
		FString MountName;
		FString RemainingPath;
		if (!SourcePath.RightChop(1).Split(TEXT("/"), &MountName, &RemainingPath) || MountName.IsEmpty()) return false;
		OutFilename = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Voxels") /
			SourceId.ToString(EGuidFormats::Digits) / TEXT("IconSources") / MountName / FPaths::GetCleanFilename(SourcePath));
		return true;
	}

	inline bool ResolveFormerAssets(const FString& SourcePath, FString& OutFilename)
	{
		FString ContentFilename;
		if (!FPackageName::TryConvertLongPackageNameToFilename(FPaths::ChangeExtension(SourcePath, TEXT("")), ContentFilename, TEXT(".png"))) return false;
		const FString ContentDirectory = FPaths::GetPath(FPaths::GetPath(FPaths::GetPath(FPaths::GetPath(ContentFilename))));
		if (!FPaths::GetCleanFilename(ContentDirectory).Equals(TEXT("Content"), ESearchCase::IgnoreCase)) return false;
		OutFilename = FPaths::ConvertRelativePathToFull(FPaths::GetPath(ContentDirectory) / TEXT("Assets/__ExternalAsset__/Voxels") /
			FPaths::GetCleanFilename(FPaths::GetPath(SourcePath)) / FPaths::GetCleanFilename(SourcePath));
		return true;
	}

	inline bool ResolveExisting(const FString& SourcePath, FString& OutFilename)
	{
		if (!Resolve(SourcePath, OutFilename)) return false;
		if (IFileManager::Get().FileExists(*OutFilename)) return true;
		FString FormerAssetsFilename;
		if (ResolveFormerAssets(SourcePath, FormerAssetsFilename) && IFileManager::Get().FileExists(*FormerAssetsFilename))
		{
			OutFilename = MoveTemp(FormerAssetsFilename);
			return true;
		}
		return FPackageName::TryConvertLongPackageNameToFilename(FPaths::ChangeExtension(SourcePath, TEXT("")), OutFilename, TEXT(".png"));
	}
}
