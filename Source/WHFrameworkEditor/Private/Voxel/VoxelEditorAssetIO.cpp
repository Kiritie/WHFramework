#include "Voxel/VoxelEditorAssetIO.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#elif PLATFORM_UNIX
#include <cstdio>
#endif
UObject* FVoxelEditorAssetIO::LoadOrCreate(UClass* Class,const FString& PackageName,FString& Error)
{
    if(!Class||!FPackageName::IsValidLongPackageName(PackageName)){Error=TEXT("Invalid asset package path");return nullptr;}
    const FString Name=FPackageName::GetLongPackageAssetName(PackageName);
    const FString ObjectPath=PackageName+TEXT(".")+Name;
    if(UObject* Existing=LoadObject<UObject>(nullptr,*ObjectPath))
    {
        if(!Existing->IsA(Class)){Error=TEXT("Asset class conflict: ")+ObjectPath;return nullptr;}
        Existing->Modify();return Existing;
    }
    UPackage* Package=CreatePackage(*PackageName);
    if(!Package){Error=TEXT("CreatePackage failed: ")+PackageName;return nullptr;}
    UObject* Asset=NewObject<UObject>(Package,Class,*Name,RF_Public|RF_Standalone|RF_Transactional);
    if(!Asset){Error=TEXT("NewObject failed: ")+ObjectPath;return nullptr;}
    FAssetRegistryModule::AssetCreated(Asset);Asset->MarkPackageDirty();return Asset;
}
bool FVoxelEditorAssetIO::Save(UObject* Asset,FString& Error)
{
    if(!Asset){Error=TEXT("Cannot save a null asset");return false;}
    UPackage* Package=Asset->GetOutermost();
    const FString Extension = Package->ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();
    const FString File=FPackageName::LongPackageNameToFilename(Package->GetName(),Extension);
    if(!IFileManager::Get().MakeDirectory(*FPaths::GetPath(File),true))
    {Error=TEXT("Cannot create asset output directory: ")+File;return false;}
    FSavePackageArgs Args;Args.TopLevelFlags=RF_Public|RF_Standalone;Args.SaveFlags=SAVE_NoError;
    Asset->MarkPackageDirty();
    if(!UPackage::SavePackage(Package,Asset,*File,Args)){Error=TEXT("Package save failed: ")+File;return false;}
    return true;
}

bool FVoxelEditorAssetIO::SaveTextAtomically(const FString& Text, const FString& Filename, FString& Error)
{
    FTCHARToUTF8 Utf8(*Text);
    return SaveBytesAtomically(MakeArrayView(reinterpret_cast<const uint8*>(Utf8.Get()), static_cast<int64>(Utf8.Length())), Filename, Error);
}

bool FVoxelEditorAssetIO::SaveBytesAtomically(TArrayView64<const uint8> Bytes, const FString& Filename, FString& Error)
{
    const FString Destination = FPaths::ConvertRelativePathToFull(Filename);
    const FString StagingDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation/VoxelAsset/Staging"));
    const FString StagingFile = StagingDirectory / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp"));
    if (Filename.IsEmpty() || !IFileManager::Get().MakeDirectory(*FPaths::GetPath(Destination), true) ||
        !IFileManager::Get().MakeDirectory(*StagingDirectory, true) ||
        !FFileHelper::SaveArrayToFile(Bytes, *StagingFile))
    {
        IFileManager::Get().Delete(*StagingFile);
        Error = TEXT("Could not write the staged file: ") + Filename;
        return false;
    }
#if PLATFORM_WINDOWS
    const bool bMoved = ::MoveFileExW(*StagingFile, *Destination, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#elif PLATFORM_UNIX
    const bool bMoved = std::rename(TCHAR_TO_UTF8(*StagingFile), TCHAR_TO_UTF8(*Destination)) == 0;
#else
    const bool bMoved = false;
#endif
    if (!bMoved)
    {
        IFileManager::Get().Delete(*StagingFile);
        Error = TEXT("Could not atomically replace the file; ensure Saved and the destination are on the same filesystem: ") + Filename;
        return false;
    }
    Error.Reset();
    return true;
}
