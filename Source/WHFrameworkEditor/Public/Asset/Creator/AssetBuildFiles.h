#pragma once

#include "CoreMinimal.h"

struct FSoftObjectPath;
struct FVoxelAssetBuild;

/** Shared package persistence and fingerprints for native asset builds. */
class WHFRAMEWORKEDITOR_API FAssetBuildFiles
{
public:
	static FString FileHash(const FString& Filename);
	static FString PackageHash(const FString& PackageName);
	static UObject* LoadUnmodifiedAsset(const FSoftObjectPath& Path);
	static bool MatchesPackageHash(const FSoftObjectPath& Path, const FString& ExpectedHash);
	static bool Save(UObject* Asset, FString& Error);
	static bool SaveManifest(UObject& Source, FVoxelAssetBuild& Record, const FVoxelAssetBuild& Candidate, FString& Error);
};

/** Reuses package hashes during one read-only dependency pass. */
class WHFRAMEWORKEDITOR_API FAssetPackageHashes
{
public:
	const FString& Read(const FSoftObjectPath& Asset);

private:
	TMap<FString, FString> ByPackage;
};
