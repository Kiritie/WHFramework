#include "Asset/Creator/AssetBuildFiles.h"

#include "Asset/Creator/AssetBuild.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"

FString FAssetBuildFiles::FileHash(const FString& InFilename)
{
	TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*InFilename));
	if (!Reader)
	{
		return FString();
	}
	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(1024 * 1024);
	FSHA1 Hasher;
	while (Reader->Tell() < Reader->TotalSize())
	{
		const int64 Count = FMath::Min<int64>(Bytes.Num(), Reader->TotalSize() - Reader->Tell());
		Reader->Serialize(Bytes.GetData(), Count);
		if (Reader->IsError())
		{
			return FString();
		}
		Hasher.Update(Bytes.GetData(), Count);
	}
	return Hasher.Finalize().ToString();
}

FString FAssetBuildFiles::PackageHash(const FString& InPackageName)
{
	const FString Filename = FPackageName::LongPackageNameToFilename(InPackageName, FPackageName::GetAssetPackageExtension());
	FString Fingerprint = FileHash(Filename);
	if (Fingerprint.IsEmpty())
	{
		return FString();
	}
	for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
	{
		const FString Sidecar = FPaths::ChangeExtension(Filename, Extension);
		const bool bExists = IFileManager::Get().FileExists(*Sidecar);
		const FString Hash = bExists ? FileHash(Sidecar) : TEXT("Absent");
		if (Hash.IsEmpty())
		{
			return FString();
		}
		Fingerprint += FString(Extension) + TEXT(":") + Hash;
	}
	const FTCHARToUTF8 Bytes(*Fingerprint);
	return FSHA1::HashBuffer(Bytes.Get(), Bytes.Length()).ToString();
}

const FString& FAssetPackageHashes::Read(const FSoftObjectPath& Asset)
{
	const FString Package = Asset.GetLongPackageName();
	if (const FString* Hash = ByPackage.Find(Package))
	{
		return *Hash;
	}
	return ByPackage.Add(Package, Package.IsEmpty() ? FString() : FAssetBuildFiles::PackageHash(Package));
}

UObject* FAssetBuildFiles::LoadUnmodifiedAsset(const FSoftObjectPath& Path)
{
	UObject* Asset = Path.TryLoad();
	if (!Asset || Asset->GetOutermost()->IsDirty() || Asset->GetPathName() != Path.ToString())
	{
		return nullptr;
	}
	return Asset;
}

bool FAssetBuildFiles::MatchesPackageHash(const FSoftObjectPath& Path, const FString& ExpectedHash)
{
	return !ExpectedHash.IsEmpty() && PackageHash(Path.GetLongPackageName()) == ExpectedHash;
}

bool FAssetBuildFiles::Save(UObject* Asset, FString& Error)
{
	if (!Asset)
	{
		Error = TEXT("Cannot save a null asset");
		return false;
	}
	UPackage* Package = Asset->GetOutermost();
	const FString Extension = Package->ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();
	const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), Extension);
	if (!IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true))
	{
		Error = TEXT("Cannot create asset output directory: ") + File;
		return false;
	}
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	Args.SaveFlags = SAVE_NoError;
	Asset->MarkPackageDirty();
	if (!UPackage::SavePackage(Package, Asset, *File, Args))
	{
		Error = TEXT("Package save failed: ") + File;
		return false;
	}
	return true;
}

bool FAssetBuildFiles::SaveManifest(UObject& Source, FVoxelAssetBuild& Record, const FVoxelAssetBuild& Candidate, FString& Error)
{
	const bool bWasDirty = Source.GetOutermost()->IsDirty();
	FVoxelAssetBuild Previous = MoveTemp(Record);
	Record = Candidate;
	if (!Save(&Source, Error))
	{
		Record = MoveTemp(Previous);
		Source.GetOutermost()->SetDirtyFlag(bWasDirty);
		return false;
	}
	return true;
}
