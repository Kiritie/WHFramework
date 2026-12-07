#include "Scene/Object/ObjectEditor.h"

#include "Animation/AnimSequence.h"
#include "Common/Asset/AssetSourceTextureEditor.h"
#include "AssetExportTask.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Engine/StaticMesh.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"
#include "Scene/Object/Outliner/SObjectOutliner.h"
#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/Texture2D.h"
#include "Exporters/Exporter.h"
#include "Exporters/FbxExportOption.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "IDesktopPlatform.h"
#include "ImageCoreUtils.h"
#include "Misc/Compression.h"
#include "Misc/Crc.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "ScopedTransaction.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "ObjectEditorTransfer"

namespace
{
	constexpr uint32 ObjectPackageMagic = 0x4B50424F; // OBPK
	constexpr uint32 ObjectPackageFirstVersion = 1;
	constexpr uint32 ObjectPackageDisplayNameVersion = 3;
	constexpr uint32 ObjectPackageVersion = ObjectPackageDisplayNameVersion;
	constexpr int32 MaxObjectPackageBytes = 1024 * 1024 * 1024;
	const TCHAR* ObjectPackageFilter = TEXT("Object Asset Package (*.objpkg)|*.objpkg");

	struct FObjectPackageArchive : FObjectAndNameAsStringProxyArchive
	{
		explicit FObjectPackageArchive(FArchive& Inner)
			: FObjectAndNameAsStringProxyArchive(Inner, false)
		{
			ArMaxSerializeSize = Inner.IsLoading() ? Inner.TotalSize() : MaxObjectPackageBytes;
		}
	};

	// These are the portable source fields. Package identity, import history and project release
	// bindings belong to the destination asset, while build references belong to its last build.
	const FName ObjectPackageProperties[] = {
		GET_MEMBER_NAME_CHECKED(UObjectAsset, Data),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, ReferenceImages),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, LOD),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, ThumbnailFraming),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, AssetName),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, MaterialOverrides),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, MontageSlotGroups),
		GET_MEMBER_NAME_CHECKED(UObjectAsset, DisplayName)
	};

	bool SerializeObjectPackageSource(FArchive& Inner, UObjectAsset& Source, uint32 Version)
	{
		FObjectPackageArchive Archive(Inner);
		UClass* Class = UObjectAsset::StaticClass();
		for (FName Name : ObjectPackageProperties)
		{
			if (Name == GET_MEMBER_NAME_CHECKED(UObjectAsset, DisplayName) && Version < ObjectPackageDisplayNameVersion)
			{
				continue;
			}
			const FProperty* Property = FindFProperty<FProperty>(Class, Name);
			check(Property);
			FStructuredArchiveFromArchive Structured(Archive);
			Property->SerializeItem(Structured.GetSlot(), Property->ContainerPtrToValuePtr<void>(&Source));
			if (Archive.IsError())
			{
				return false;
			}
		}
		return !Archive.IsError();
	}

	bool SaveObjectPackage(UObjectAsset& Source, const FString& Filename)
	{
		TArray<uint8> Payload;
		FMemoryWriter Writer(Payload, true);
		if (!SerializeObjectPackageSource(Writer, Source, ObjectPackageVersion) || Payload.IsEmpty() || Payload.Num() > MaxObjectPackageBytes)
		{
			return false;
		}

		TArray<uint8> Compressed;
		Compressed.SetNumUninitialized(FCompression::CompressMemoryBound(NAME_Zlib, Payload.Num()));
		int32 CompressedSize = Compressed.Num();
		if (!FCompression::CompressMemory(NAME_Zlib, Compressed.GetData(), CompressedSize, Payload.GetData(), Payload.Num()) ||
			CompressedSize <= 0 || CompressedSize > MaxObjectPackageBytes)
		{
			return false;
		}
		const FString TemporaryFilename = Filename + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
		IFileManager& Files = IFileManager::Get();
		TUniquePtr<FArchive> File(Files.CreateFileWriter(*TemporaryFilename));
		if (!File)
		{
			return false;
		}
		uint32 Magic = ObjectPackageMagic;
		uint32 Version = ObjectPackageVersion;
		int32 PayloadSize = Payload.Num();
		uint32 Checksum = FCrc::MemCrc32(Payload.GetData(), PayloadSize);
		*File << Magic << Version << PayloadSize << CompressedSize << Checksum;
		File->Serialize(Compressed.GetData(), CompressedSize);
		const bool bWritten = File->Close() && !File->IsError();
		File.Reset();
		const bool bSaved = bWritten && Files.Move(*Filename, *TemporaryFilename);
		if (!bSaved)
		{
			Files.Delete(*TemporaryFilename);
		}
		return bSaved;
	}

	bool LoadObjectPackage(const FString& Filename, UObjectAsset& Destination)
	{
		TUniquePtr<FArchive> File(IFileManager::Get().CreateFileReader(*Filename));
		constexpr int64 HeaderSize = 5 * sizeof(uint32);
		if (!File || File->TotalSize() <= HeaderSize || File->TotalSize() > HeaderSize + MaxObjectPackageBytes)
		{
			return false;
		}
		uint32 Magic = 0;
		uint32 Version = 0;
		int32 PayloadSize = 0;
		int32 CompressedSize = 0;
		uint32 Checksum = 0;
		*File << Magic << Version << PayloadSize << CompressedSize << Checksum;
		if (File->IsError() || Magic != ObjectPackageMagic || Version < ObjectPackageFirstVersion || Version > ObjectPackageVersion ||
			PayloadSize <= 0 || PayloadSize > MaxObjectPackageBytes ||
			CompressedSize != File->TotalSize() - File->Tell())
		{
			return false;
		}
		TArray<uint8> Payload;
		Payload.SetNumUninitialized(PayloadSize);
		{
			TArray<uint8> Compressed;
			Compressed.SetNumUninitialized(CompressedSize);
			File->Serialize(Compressed.GetData(), CompressedSize);
			if (File->IsError() || !FCompression::UncompressMemory(NAME_Zlib, Payload.GetData(), PayloadSize,
				Compressed.GetData(), CompressedSize) || FCrc::MemCrc32(Payload.GetData(), PayloadSize) != Checksum)
			{
				return false;
			}
		}
		FMemoryReader Reader(Payload, true);
		if (!SerializeObjectPackageSource(Reader, Destination, Version) || !Reader.AtEnd())
		{
			return false;
		}
		Destination.LOD.UpgradeLegacyLevels();
		return true;
	}

	const FVoxelAssetProduct* FindObjectExportProduct(const UObjectAsset* Source, FGuid Id, FName Kind)
	{
		return Source && Id.IsValid() && Source->LastBuild.IsSavedFor(Source->Id) ? Source->LastBuild.FindProduct(Id, Kind) : nullptr;
	}

	void ExportObjectProduct(UObject& Object, const FString& Name, const TCHAR* Extension, FText& Status)
	{
		IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
		if (!Desktop)
		{
			Status = LOCTEXT("ExportDialogUnavailable", "File dialog is unavailable.");
			return;
		}
		const FString FileType = FString::Printf(TEXT("%s (*.%s)|*.%s"), *FString(Extension).ToUpper(), Extension, Extension);
		TArray<FString> Files;
		if (!Desktop->SaveFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
			LOCTEXT("ExportTitle", "Export Object Content").ToString(), FPaths::ProjectSavedDir(),
			FPaths::MakeValidFileName(Name, TEXT('_')) + TEXT(".") + Extension,
			FileType, 0, Files) || Files.IsEmpty())
		{
			return;
		}
		const FString Filename = Files[0];
		if (!FPaths::GetExtension(Filename).Equals(Extension, ESearchCase::IgnoreCase))
		{
			Status = FText::Format(LOCTEXT("WrongExtension", "Select a file with the .{0} extension."), FText::FromString(Extension));
			return;
		}
		TStrongObjectPtr<UAssetExportTask> Task(NewObject<UAssetExportTask>());
		Task->Object = &Object;
		Task->Filename = FPaths::Combine(FPaths::GetPath(Filename),
			FString::Printf(TEXT(".ObjectExport-%s.%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits), Extension));
		Task->bAutomated = true;
		Task->bReplaceIdentical = true;
		if (Object.IsA<UAnimSequence>())
		{
			UFbxExportOption* Options = NewObject<UFbxExportOption>(Task.Get());
			Options->bExportPreviewMesh = false;
			Task->Options = Options;
		}
		IFileManager& Filesystem = IFileManager::Get();
		const bool bExported = UExporter::RunAssetExportTask(Task.Get()) && Filesystem.FileSize(*Task->Filename) > 0 &&
			Filesystem.Move(*Filename, *Task->Filename);
		if (!bExported)
		{
			Filesystem.Delete(*Task->Filename);
		}
		Status = bExported ? FText::Format(LOCTEXT("Exported", "Exported to {0}."), FText::FromString(Filename))
			: Task->Errors.IsEmpty() ? LOCTEXT("ExportFailed", "Unreal could not export this content.")
			: FText::FromString(FString::Join(Task->Errors, TEXT("\n")));
	}
}

void FObjectEditor::TransferSourcePackage(bool bImport)
{
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	if (!Source || !Desktop || (bImport && (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)))
	{
		return;
	}
	if (!bImport && Source->Data.Faces.IsEmpty())
	{
		Status = LOCTEXT("PackageRequiresMesh", "Import or create an editable object mesh before exporting a package.");
		return;
	}
	const void* Parent = FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr);
	const FString Directory = Source->SourceFile.IsEmpty() ? FPaths::ProjectSavedDir() : FPaths::GetPath(Source->SourceFile);
	const FString Name = Source->AssetName.IsNone() ? Source->GetName() : Source->AssetName.ToString();
	TArray<FString> Files;
	const bool bChosen = bImport
		? Desktop->OpenFileDialog(Parent, LOCTEXT("ImportPackageTitle", "Import Object Package").ToString(),
			Directory, FString(), ObjectPackageFilter, 0, Files)
		: Desktop->SaveFileDialog(Parent, LOCTEXT("ExportPackageTitle", "Export Whole Object Asset").ToString(),
			Directory, FPaths::MakeValidFileName(Name) + TEXT(".objpkg"), ObjectPackageFilter, 0, Files);
	if (!bChosen || Files.IsEmpty())
	{
		return;
	}
	const FString& Filename = Files[0];
	if (!FPaths::GetExtension(Filename).Equals(TEXT("objpkg"), ESearchCase::IgnoreCase))
	{
		Status = LOCTEXT("WrongPackageExtension", "Select a file with the .objpkg extension.");
		return;
	}

	if (!bImport)
	{
		Status = SaveObjectPackage(*Source, Filename)
			? FText::Format(LOCTEXT("PackageSaved", "Object package exported to {0}."), FText::FromString(Filename))
			: LOCTEXT("PackageSaveFailed", "Could not write the object package.");
		return;
	}
	const TStrongObjectPtr<UObjectAsset> Imported(NewObject<UObjectAsset>());
	Imported->DisplayName = Source->DisplayName;
	if (!LoadObjectPackage(Filename, *Imported))
	{
		Status = LOCTEXT("PackageReadFailed", "Could not read the object package. The file is invalid or its version is unsupported.");
		return;
	}
	FString Error;
	if (!FObjectAssetEditorService::ValidateAuthoringData(*Imported, Error))
	{
		Status = FText::FromString(Error);
		return;
	}
	const FCharacterSourceData& Existing = Source->Data;
	const bool bHasContent = !Existing.Vertices.IsEmpty() || !Existing.Parts.IsEmpty() || !Existing.Bones.IsEmpty() ||
		!Existing.Animations.IsEmpty() || !Existing.Materials.IsEmpty() || !Existing.Textures.IsEmpty() ||
		!Existing.Sockets.IsEmpty() || !Existing.RuntimeIKChains.IsEmpty() || !Existing.Collision.IsEmpty() ||
		!Existing.Poses.IsEmpty() || !Source->ReferenceImages.IsEmpty() || !Source->Inputs.IsEmpty();
	if (bHasContent && FMessageDialog::Open(EAppMsgType::YesNo,
		LOCTEXT("ConfirmPackageReplace", "Replace this asset's editable object source with the selected package?")) != EAppReturnType::Yes)
	{
		return;
	}
	EndViewportInteraction(true);
	SelectMeshObject(FGuid());
	if (Outliner)
	{
		Outliner->SelectMeshPartInTree(FGuid());
	}
	{
		const FScopedTransaction Transaction(LOCTEXT("ImportPackageTransaction", "Import Object Package"));
		Source->Modify();
		Source->Data = MoveTemp(Imported->Data);
		Source->Data.ClearLegacyOutlinerLocks();
		Source->ReferenceImages = MoveTemp(Imported->ReferenceImages);
		Source->LOD = MoveTemp(Imported->LOD);
		Source->ThumbnailFraming = Imported->ThumbnailFraming;
		Source->AssetName = Imported->AssetName;
		Source->DisplayName = MoveTemp(Imported->DisplayName);
		Source->MaterialOverrides = MoveTemp(Imported->MaterialOverrides);
		Source->MontageSlotGroups = MoveTemp(Imported->MontageSlotGroups);
		Source->SourceFile.Reset();
		Source->FileHash.Reset();
		Source->ImportedDataHash.Reset();
		Source->Inputs.Reset();
		Source->AnimationFiles.Reset();
	}
	Refresh(&Error);
	Status = Error.IsEmpty() ? LOCTEXT("PackageLoaded", "Object package imported. Build to update the native assets.")
		: FText::Format(LOCTEXT("PackagePreviewError", "Object package imported. Preview: {0}"), FText::FromString(Error));
}

bool FObjectEditor::CanExportBuiltProduct(bool bAnimation) const
{
	const FGuid Id = bAnimation ? ActiveAnimation : Source ? Source->Id : FGuid();
	return FindObjectExportProduct(Source, Id, bAnimation ? TEXT("Animation") :
		Source && !Source->Data.Vertices.IsEmpty() && Source->Data.Bones.IsEmpty() ? TEXT("StaticMesh") : TEXT("SkeletalMesh")) != nullptr;
}

void FObjectEditor::ExportBuiltProduct(bool bAnimation)
{
	const FGuid Id = bAnimation ? ActiveAnimation : Source ? Source->Id : FGuid();
	const FVoxelAssetProduct* Product = FindObjectExportProduct(Source, Id, bAnimation ? TEXT("Animation") :
		Source && !Source->Data.Vertices.IsEmpty() && Source->Data.Bones.IsEmpty() ? TEXT("StaticMesh") : TEXT("SkeletalMesh"));
	UObject* Object = Product ? Product->Asset.TryLoad() : nullptr;
	if (!Object || !(bAnimation ? Object->IsA<UAnimSequence>() : (Object->IsA<USkeletalMesh>() || Object->IsA<UStaticMesh>())))
	{
		Status = LOCTEXT("MissingProduct", "The saved build product could not be loaded.");
		return;
	}
	const TStrongObjectPtr<UObject> ProductObject(Object);
	ExportObjectProduct(*ProductObject.Get(), ProductObject->GetName(), TEXT("fbx"), Status);
}

bool FObjectEditor::CanExportSelectedImage() const
{
	const FAssetSourceTexture* Image = GetSelectedImage();
	return Image && Image->HasPixels() && Image->Format != TSF_Invalid &&
		!ERawImageFormat::IsHDR(FImageCoreUtils::ConvertToRawImageFormat(Image->Format));
}

void FObjectEditor::ExportSelectedImage()
{
	const FAssetSourceTexture* Image = GetSelectedImage();
	if (!Image || !CanExportSelectedImage())
	{
		return;
	}
	FString Error;
	const TStrongObjectPtr<UTexture2D> Texture(AssetSourceTextureEditor::CreatePreview(*Image, Error));
	if (!Texture)
	{
		Status = FText::FromString(Error);
		return;
	}
	ExportObjectProduct(*Texture.Get(), Image->Name.IsNone() ? TEXT("Image") : Image->Name.ToString(), TEXT("png"), Status);
}

#undef LOCTEXT_NAMESPACE
