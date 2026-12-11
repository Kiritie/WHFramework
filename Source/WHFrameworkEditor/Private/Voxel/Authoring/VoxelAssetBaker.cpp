#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Asset/Creator/AssetBuildFiles.h"
#include "Common/Asset/AssetAuthoringMeshLOD.h"
#include "Common/Asset/AssetStaticMeshAttachments.h"
#include "Common/Asset/AssetStaticMeshBuild.h"

#include "Common/Animation/AnimationAuthoring.h"
#include "Common/Animation/AnimationAuthoringImport.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/Async.h"
#include "AutoReimport/AutoReimportManager.h"
#include "BoneWeights.h"
#include "Camera/CameraTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Common/Asset/AssetAuthoringPreviewScene.h"
#include "Components/StaticMeshComponent.h"
#include "Dom/JsonObject.h"
#include "EditorFramework/AssetImportData.h"
#include "Editor/UnrealEdEngine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSourceData.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Rig/IKRigDefinition.h"
#include "RigEditor/IKRigController.h"
#include "Retargeter/IKRetargeter.h"
#include "RetargetEditor/IKRetargeterController.h"
#include "Common/Asset/AssetAuthoringRetarget.h"
#include "Common/Asset/AssetMontageSlots.h"
#include "Common/Asset/ScopedExternalAssetVisibility.h"
#include "Common/Asset/ScopedGeneratedAssetTransaction.h"
#include "JsonObjectConverter.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionShadowReplace.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "MaterialShared.h"
#include "MeshDescription.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Misc/SlowTask.h"
#include "ObjectTools.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PreviewScene.h"
#include "ReferenceSkeleton.h"
#include "Serialization/Archive.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UnrealEdGlobals.h"
#include "Viewports.h"
#include "SkeletalMeshAttributes.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshResources.h"
#include "Voxel/Authoring/VoxelAssetGeometryTools.h"
#include "StaticToSkeletalMeshConverter.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UnrealClient.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "VoxelAssetIconSource.h"
#include "Voxel/VoxelEditorAssetIO.h"

#define LOCTEXT_NAMESPACE "VoxelAssetBaker"

static bool UsesStaticFoliageWind(const FVoxelAssetData& Data)
{
	return Data.Bones.IsEmpty() && Data.bStaticFoliageWind;
}

class FVoxelAssetBuildJob
{
public:
	FVoxelAssetBuildJob(const FVoxelAssetData& InData, const FString& InSourceHash, const FGuid& InBuildId,
		TFunctionRef<bool()> InIsCancelled, FVoxelAssetBuild& OutBuild, FString& OutError,
		const FVoxelAssetThumbnailFraming& InIconFraming);
	bool Run();
	UObject* BuildLODPreview();

private:
	bool Begin();
	bool InitializeSourceGeometry();
	bool Step(const FText& InLabel);
	bool IsCancelled();
	bool WriteReceipt();
	bool SaveProduct(UObject& InAsset, const FGuid& InSource, FName InKind);
	void AddProduct(UObject& InAsset, const FGuid& InSource, FName InKind, const FString& InPackageHash = FString());
	FString AssetPath(const FString& InRoot, const FString& InPrefix, FName InName, const FGuid& InSource = FGuid()) const;
	bool IsPartVisible(const FGuid& InPart) const;
	UObject* Reuse(UClass& InClass, const FString& InPackageName, const FGuid& InSource, FName InKind, bool& bOutFound);
	UObject* Create(UClass& InClass, const FString& InPackageName, UObject* Template = nullptr);
	bool BuildMaterials();
	bool GenerateMesh(FVoxelAssetMeshResult& OutMesh, const FGuid& InPart, bool bInIncludeSeparate);
	bool Describe(const FVoxelAssetMeshResult& InMesh, FMeshDescription& OutDescription, TArray<UMaterialInterface*>& OutMaterials, TArray<FName>& OutSlotNames, bool bInSkinned);
	bool BuildStaticMesh(const FVoxelAssetMeshResult& InMesh, const FGuid& InSource, FName InName, FName InKind, const FGuid& InOnlyPart, UStaticMesh*& OutMesh, bool bPreview = false);
	bool BuildReferenceSkeleton(bool bPreview = false);
	bool BuildSkeletalMesh(const FVoxelAssetMeshResult& InMesh, bool bPreview = false);
	bool BuildRetargetAssets();
	bool BuildRuntimeIKRig();
	bool BuildPhysics();
	bool BuildAnimation(const FAnimationAuthoringClip& InClip);
	bool BuildIcon(UObject& InMesh);
	bool ModelTransform(const FGuid& InPart, const FGuid& InBone, const FTransform& InLocal, FTransform& OutModel) const;
	bool SetStaticCollision(UStaticMesh& InMesh, const FGuid& InOnlyPart, bool bInIncludeSeparate);
	bool SetStaticSockets(UStaticMesh& InMesh, const FGuid& InOnlyPart, bool bInIncludeSeparate);
	bool SetSkeletalSockets();

	const FVoxelAssetData& Data;
	const FString SourceHash;
	const FVoxelAssetThumbnailFraming IconFraming;
	const FGuid BuildId;
	TFunctionRef<bool()> Cancel;
	FVoxelAssetBuild& Build;
	FString& Error;
	FScopedSlowTask Progress;
	FString ReceiptFilename;
	TMap<FString, FString> SavedHashes;
	TMap<FGuid, UMaterialInterface*> Materials;
	TMap<FGuid, FTransform> PartTransforms;
	FAnimationAuthoringRig Rig;
	TArray<FTransform> ReferenceComponent;
	FReferenceSkeleton ReferenceSkeleton;
	TMap<FGuid, int32> ExportBoneIndices;
	TArray<TStrongObjectPtr<UObject>> KeepAlive;
	USkeleton* Skeleton = nullptr;
	USkeletalMesh* SkeletalMesh = nullptr;
	bool bOwnSkeleton = false;
};

FVoxelAssetBuildJob::FVoxelAssetBuildJob(const FVoxelAssetData& InData, const FString& InSourceHash, const FGuid& InBuildId,
	TFunctionRef<bool()> InIsCancelled, FVoxelAssetBuild& OutBuild, FString& OutError,
	const FVoxelAssetThumbnailFraming& InIconFraming)
	: Data(InData)
	, SourceHash(InSourceHash)
	, IconFraming(InIconFraming)
	, BuildId(InBuildId)
	, Cancel(InIsCancelled)
	, Build(OutBuild)
	, Error(OutError)
	, Progress(static_cast<float>(InData.Palette.Num() + InData.Parts.Num() + InData.Clips.Num() + 8), LOCTEXT("Build", "Build voxel asset"))
{
}

bool FVoxelAssetBuildJob::InitializeSourceGeometry()
{
	if (!FVoxelAssetMesh::PartTransforms(Data, PartTransforms, Error) || !FAnimationAuthoring::CompileRig(Data.Bones, Rig, Error))
	{
		return false;
	}
	TArray<FTransform> ReferenceLocal;
	if (!FAnimationAuthoring::Evaluate(Rig, nullptr, 0.0, ReferenceLocal, ReferenceComponent, Error))
	{
		return false;
	}
	return true;
}

UObject* FVoxelAssetBuildJob::BuildLODPreview()
{
	if (!FVoxelAssetEditing::Validate(Data, Error) || !FVoxelAssetGeometryTools::ValidateLOD(Data.LOD, Error) ||
		!InitializeSourceGeometry())
	{
		return nullptr;
	}
	Progress.MakeDialogDelayed(0.5f, true);
	FVoxelAssetMeshResult Mesh;
	if (!GenerateMesh(Mesh, FGuid(), true) || Mesh.ExposedFaces == 0)
	{
		if (Error.IsEmpty()) Error = TEXT("No geometry is available for the LOD preview.");
		return nullptr;
	}
	for (const FVoxelAssetPalette& Palette : Data.Palette)
	{
		UMaterialInterface* Material = FVoxelAssetBaker::CreateMaterial(Palette, nullptr, NAME_None, false, Error, UsesStaticFoliageWind(Data));
		if (!Material) return nullptr;
		Materials.Add(Palette.Id, Material);
		KeepAlive.Emplace(Material);
	}
	if (!Rig.Bones.IsEmpty())
	{
		return BuildReferenceSkeleton(true) && BuildSkeletalMesh(Mesh, true) ? SkeletalMesh : nullptr;
	}
	UStaticMesh* Static = nullptr;
	return BuildStaticMesh(Mesh, Data.Id, Data.Name, TEXT("CombinedStaticMesh"), FGuid(), Static, true) ? Static : nullptr;
}

UObject* FVoxelAssetBaker::CreateLODPreview(const FVoxelAssetData& Data, FString& Error)
{
	FVoxelAssetBuild PreviewBuild;
	const auto IsCancelled = [] { return false; };
	FVoxelAssetBuildJob Job(Data, FString(), FGuid(), IsCancelled, PreviewBuild, Error, {});
	return Job.BuildLODPreview();
}

bool FVoxelAssetBuildJob::Begin()
{
	if (!IsInGameThread())
	{
		Error = TEXT("Asset creation must run on the editor game thread.");
		return false;
	}
	if (!BuildId.IsValid() || SourceHash.IsEmpty() || !FVoxelAssetEditing::Validate(Data, Error) ||
		SourceHash != FVoxelAssetBaker::SourceFingerprint(Data, IconFraming))
	{
		if (Error.IsEmpty())
		{
			Error = TEXT("Build identity or source fingerprint is invalid.");
		}
		return false;
	}
	for (const FString* Root : {&Data.Paths.Meshes, &Data.Paths.Materials, &Data.Paths.Animations, &Data.Paths.Textures, &Data.Paths.DataAssets})
	{
		if (!FPackageName::IsValidLongPackageName(*Root) || (*Root == TEXT("/Engine") || Root->StartsWith(TEXT("/Engine/"))) || Root->Contains(TEXT("..")))
		{
			Error = TEXT("Every output root must be an explicit writable content package path.");
			return false;
		}
	}
	if (Data.Paths.IconSources.IsEmpty() || Data.Paths.IconSources.Contains(TEXT("..")) || Data.Paths.IconSources.Contains(TEXT(":")) || (!FPaths::IsRelative(Data.Paths.IconSources) && !FPackageName::IsValidLongPackageName(Data.Paths.IconSources)))
	{
		Error = TEXT("Icon source directory must be a valid content mount path or a legacy relative Assets path.");
		return false;
	}
	if (!InitializeSourceGeometry())
	{
		return false;
	}
	Build = FVoxelAssetBuild();
	Build.Id = BuildId;
	Build.SourceId = Data.Id;
	Build.SourceHash = SourceHash;
	const FString IdentityDirectory = TEXT("/__ExternalAsset__/Voxels/") + Data.Id.ToString(EGuidFormats::Digits);
	if (!Data.Paths.DataAssets.EndsWith(IdentityDirectory) || Data.Paths.Meshes != Data.Paths.DataAssets ||
		Data.Paths.Materials != Data.Paths.DataAssets || Data.Paths.Animations != Data.Paths.DataAssets ||
		Data.Paths.Textures != Data.Paths.DataAssets || Data.Paths.IconSources != Data.Paths.DataAssets)
	{
		Error = TEXT("Build output must be in the owning module's managed voxel directory.");
		return false;
	}
	ReceiptFilename = FPaths::ProjectSavedDir() / TEXT("Voxels") / Data.Id.ToString(EGuidFormats::Digits) / TEXT("Builds") / (BuildId.ToString(EGuidFormats::Digits) + TEXT(".json"));
	if (IFileManager::Get().FileExists(*ReceiptFilename))
	{
		FString Json;
		TSharedPtr<FJsonObject> Receipt;
		if (!FFileHelper::LoadFileToString(Json, *ReceiptFilename) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Receipt) || !Receipt.IsValid())
		{
			Error = TEXT("Cannot read this build checkpoint. Start a new build identity.");
			return false;
		}
		const TSharedPtr<FJsonObject>* BuildObject = nullptr;
		double Version = 0.0;
		if (!Receipt->TryGetNumberField(TEXT("Version"), Version) || Version != 1.0 || !Receipt->TryGetObjectField(TEXT("Build"), BuildObject) || !FJsonObjectConverter::JsonObjectToUStruct(BuildObject->ToSharedRef(), FVoxelAssetBuild::StaticStruct(), &Build, 0, 0) || Build.Id != BuildId || Build.SourceId != Data.Id || Build.SourceHash != SourceHash)
		{
			Error = TEXT("Build checkpoint does not match this source or builder version.");
			return false;
		}
		const TSharedPtr<FJsonObject>* Hashes = nullptr;
		if (Receipt->TryGetObjectField(TEXT("Hashes"), Hashes))
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Entry : (*Hashes)->Values)
			{
				FString Hash;
				if (Entry.Value->TryGetString(Hash))
				{
					SavedHashes.Add(Entry.Key, Hash);
				}
			}
		}
	}
	Build.bSaved = false;
	if (!IsRunningCommandlet())
	{
		Progress.MakeDialog(true);
	}
	return WriteReceipt();
}

bool FVoxelAssetBuildJob::IsCancelled()
{
	if (Cancel() || Progress.ShouldCancel())
	{
		Error = TEXT("Build cancelled. Accepted source and the previously published build are unchanged.");
		return true;
	}
	return false;
}

bool FVoxelAssetBuildJob::Step(const FText& InLabel)
{
	Progress.EnterProgressFrame(1.0f, InLabel);
	return !IsCancelled();
}

FString FVoxelAssetBuildJob::AssetPath(const FString& InRoot, const FString& InPrefix, FName InName, const FGuid& InSource) const
{
	const FString Key = BuildId.ToString(EGuidFormats::Digits) + TEXT("|") + InPrefix + TEXT("|") + InName.ToString() + TEXT("|") + InSource.ToString(EGuidFormats::Digits);
	const FString Hash = FMD5::HashAnsiString(*Key);
	return InRoot / Hash;
}

FString FVoxelAssetBaker::FileHash(const FString& InFilename)
{
	return FAssetBuildFiles::FileHash(InFilename);
}

FString FVoxelAssetBaker::PackageHash(const FString& InPackageName)
{
	return FAssetBuildFiles::PackageHash(InPackageName);
}

bool FVoxelAssetBaker::ValidateProducts(const FVoxelAssetBuild& InBuild, FString& OutError, const UVoxelAsset* InOwner,
	bool bValidateSkeletalReferences)
{
	OutError.Reset();
	if (!IsInGameThread() || !InBuild.IsSavedFor(InBuild.SourceId) || InBuild.Products.Num() > 4096 || InBuild.SourceFiles.IsEmpty() || InBuild.SourceFiles.Num() > 128 || InBuild.SourceHashes.Num() != InBuild.SourceFiles.Num())
	{
		OutError = TEXT("Product validation requires a completed, bounded build manifest on the editor game thread.");
		return false;
	}
	const TMap<FName, UClass*> ProductClasses =
	{
		{TEXT("StaticMesh"), UStaticMesh::StaticClass()},
		{TEXT("CombinedStaticMesh"), UStaticMesh::StaticClass()},
		{TEXT("PartMesh"), UStaticMesh::StaticClass()},
		{TEXT("SkeletalMesh"), USkeletalMesh::StaticClass()},
		{TEXT("Skeleton"), USkeleton::StaticClass()},
		{TEXT("IKRig"), UIKRigDefinition::StaticClass()},
		{TEXT("RuntimeIKRig"), UIKRigDefinition::StaticClass()},
		{TEXT("Retargeter"), UIKRetargeter::StaticClass()},
		{TEXT("PhysicsAsset"), UPhysicsAsset::StaticClass()},
		{TEXT("Animation"), UAnimSequence::StaticClass()},
		{TEXT("Material"), UMaterialInterface::StaticClass()},
		{TEXT("Icon"), UTexture2D::StaticClass()}
	};
	const FString SourceSegment = TEXT("/__ExternalAsset__/Voxels/") + InBuild.SourceId.ToString(EGuidFormats::Digits) + TEXT("/");
	const FString ExpectedDirectory = InOwner ? InOwner->GetManagedRoot() / InOwner->Data.Id.ToString(EGuidFormats::Digits) : FString();
	if (InOwner && (InOwner->Data.Id != InBuild.SourceId || ExpectedDirectory.IsEmpty()))
	{
		OutError = TEXT("The build belongs to a different voxel source.");
		return false;
	}
	TMap<FGuid, TSet<FName>> Identities;
	TSet<FString> GeneratedObjects;
	TArray<TStrongObjectPtr<UObject>> Loaded;
	for (const FVoxelAssetProduct& Product : InBuild.Products)
	{
		UClass* const* ExpectedClass = ProductClasses.Find(Product.Kind);
		TSet<FName>& Kinds = Identities.FindOrAdd(Product.Source);
		const FString ObjectPath = Product.Asset.ToString();
		const FString PackageName = Product.Asset.GetLongPackageName();
		FGuid PackageId;
		const FString PackageAssetName = FPackageName::GetLongPackageAssetName(PackageName);
		const bool bManagedPackage = FPaths::GetPath(PackageName).EndsWith(SourceSegment.LeftChop(1)) &&
			FGuid::ParseExact(PackageAssetName, EGuidFormats::Digits, PackageId) && PackageId.IsValid() &&
			Product.Asset.GetAssetName() == PackageAssetName;
		if (!Product.Source.IsValid() || !ExpectedClass || Kinds.Contains(Product.Kind) || !FPackageName::IsValidObjectPath(ObjectPath) || Product.Asset.GetSubPathString().Len() != 0 || !FPackageName::DoesPackageExist(PackageName))
		{
			OutError = TEXT("Product identity, type or saved package is invalid: ") + ObjectPath;
			return false;
		}
		Kinds.Add(Product.Kind);
		const bool bMayBeExternal = Product.Kind == TEXT("Material") || Product.Kind == TEXT("Skeleton");
		if (Product.PackageHash.IsEmpty())
		{
			if (!bMayBeExternal || PackageName.Contains(SourceSegment))
			{
				OutError = TEXT("A generated product has no persistent package digest. Rebuild this source: ") + ObjectPath;
				return false;
			}
		}
		else if (!bManagedPackage || (InOwner && FPaths::GetPath(PackageName) != ExpectedDirectory) || !FAssetBuildFiles::MatchesPackageHash(Product.Asset, Product.PackageHash))
		{
			OutError = TEXT("A generated product or its sidecar files changed after the build: ") + ObjectPath;
			return false;
		}
		if (!Product.PackageHash.IsEmpty())
		{
			if (GeneratedObjects.Contains(ObjectPath))
			{
				OutError = TEXT("Generated products must have distinct asset identities: ") + ObjectPath;
				return false;
			}
			GeneratedObjects.Add(ObjectPath);
		}
		UObject* Asset = FAssetBuildFiles::LoadUnmodifiedAsset(Product.Asset);
		if (!Asset || !Asset->IsA(*ExpectedClass))
		{
			OutError = TEXT("A product could not be loaded, has changed identity/class, or contains unsaved edits: ") + ObjectPath;
			return false;
		}
		Loaded.Emplace(Asset);
	}
	if (bValidateSkeletalReferences)
	{
		const auto Resolve = [&InBuild](FName Kind) -> UObject*
		{
			const FVoxelAssetProduct* Product = InBuild.FindProduct(InBuild.SourceId, Kind);
			return Product ? Product->Asset.ResolveObject() : nullptr;
		};
		const USkeletalMesh* Mesh = Cast<USkeletalMesh>(Resolve(TEXT("SkeletalMesh")));
		const USkeleton* Skeleton = Cast<USkeleton>(Resolve(TEXT("Skeleton")));
		if (InOwner && !InOwner->Data.Bones.IsEmpty() &&
			!AssetMontageSlots::Validate(Skeleton, InOwner->Data.MontageSlotGroups, OutError)) return false;
		if (Mesh && (!Skeleton || Mesh->GetSkeleton() != Skeleton))
		{
			OutError = TEXT("The built voxel mesh does not use its recorded skeleton. Rebuild this source.");
			return false;
		}
		for (const TStrongObjectPtr<UObject>& Product : Loaded)
		{
			if (const UAnimSequence* Sequence = Cast<UAnimSequence>(Product.Get()); Sequence &&
				(!Mesh || Sequence->GetSkeleton() != Skeleton))
			{
				OutError = TEXT("The built voxel animation uses a different skeleton. Rebuild this source: ") + Sequence->GetPathName();
				return false;
			}
			if (const UIKRigDefinition* Rig = Cast<UIKRigDefinition>(Product.Get()); Rig &&
				(!Mesh || Rig->GetPreviewMesh() != Mesh))
			{
				OutError = TEXT("The built voxel IK rig uses a different mesh. Rebuild this source: ") + Rig->GetPathName();
				return false;
			}
		}
		const UIKRigDefinition* TargetRig = Cast<UIKRigDefinition>(Resolve(TEXT("IKRig")));
		if (const UIKRetargeter* Retargeter = Cast<UIKRetargeter>(Resolve(TEXT("Retargeter"))); Retargeter &&
			(!Mesh || !TargetRig || Retargeter->GetIKRig(ERetargetSourceOrTarget::Target) != TargetRig))
		{
			OutError = TEXT("The built voxel retargeter uses a different target rig. Rebuild this source: ") + Retargeter->GetPathName();
			return false;
		}
	}
	TSet<FString> SeenFiles;
	for (const FString& RelativeFilename : InBuild.SourceFiles)
	{
		const FString* ExpectedHash = InBuild.SourceHashes.Find(RelativeFilename);
		const bool bManaged = RelativeFilename.StartsWith(TEXT("/")) && RelativeFilename.Contains(SourceSegment);
		const bool bLegacy = FPaths::IsRelative(RelativeFilename) && RelativeFilename.StartsWith(TEXT("Assets/"));
		FGuid FileId;
		if (!ExpectedHash || ExpectedHash->IsEmpty() || SeenFiles.Contains(RelativeFilename) || (!bManaged && !bLegacy) ||
			(InOwner && (!bManaged || FPaths::GetPath(RelativeFilename) != ExpectedDirectory)) ||
			RelativeFilename.Contains(TEXT("..")) || RelativeFilename.Contains(TEXT(":")) || !FGuid::ParseExact(FPaths::GetBaseFilename(RelativeFilename), EGuidFormats::Digits, FileId) || !FileId.IsValid() || !FPaths::GetExtension(RelativeFilename).Equals(TEXT("png"), ESearchCase::IgnoreCase))
		{
			OutError = TEXT("A generated source file is outside its build identity or lacks a persistent digest: ") + RelativeFilename;
			return false;
		}
		SeenFiles.Add(RelativeFilename);
		FString Filename;
		if (bManaged)
		{
			if (!VoxelAssetIconSource::ResolveExisting(RelativeFilename, Filename))
			{
				OutError = TEXT("The icon source mount is unavailable: ") + RelativeFilename;
				return false;
			}
		}
		else
		{
			Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / RelativeFilename);
		}
		// Generated PNGs are a cache. Their absence must not invalidate saved products.
		if (IFileManager::Get().FileExists(*Filename) && *ExpectedHash != FileHash(Filename))
		{
			OutError = TEXT("A standalone icon source is missing or changed after the build: ") + RelativeFilename;
			return false;
		}
	}
	return true;
}

bool FVoxelAssetBuildJob::IsPartVisible(const FGuid& InPart) const
{
	FGuid Current = InPart;
	while (Current.IsValid())
	{
		const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&Current](const FVoxelAssetPart& Entry) { return Entry.Id == Current; });
		if (!Part || !Part->bVisible)
		{
			return false;
		}
		Current = Part->Parent;
	}
	return true;
}

bool FVoxelAssetBuildJob::WriteReceipt()
{
	TSharedRef<FJsonObject> Receipt = MakeShared<FJsonObject>();
	TSharedRef<FJsonObject> BuildObject = MakeShared<FJsonObject>();
	if (!FJsonObjectConverter::UStructToJsonObject(FVoxelAssetBuild::StaticStruct(), &Build, BuildObject, 0, 0))
	{
		Error = TEXT("Cannot serialize the build checkpoint.");
		return false;
	}
	Receipt->SetNumberField(TEXT("Version"), 1);
	Receipt->SetObjectField(TEXT("Build"), BuildObject);
	TSharedRef<FJsonObject> Hashes = MakeShared<FJsonObject>();
	for (const TPair<FString, FString>& Entry : SavedHashes)
	{
		Hashes->SetStringField(Entry.Key, Entry.Value);
	}
	Receipt->SetObjectField(TEXT("Hashes"), Hashes);
	FString Json;
	if (!FJsonSerializer::Serialize(Receipt, TJsonWriterFactory<>::Create(&Json)) || !IFileManager::Get().MakeDirectory(*FPaths::GetPath(ReceiptFilename), true))
	{
		Error = TEXT("Cannot write the build checkpoint directory.");
		return false;
	}
	if (!FVoxelEditorAssetIO::SaveTextAtomically(Json, ReceiptFilename, Error))
	{
		Error = TEXT("Cannot commit the build checkpoint. Generated files remain unadvertised. ") + Error;
		return false;
	}
	return true;
}

FName FVoxelAssetBaker::GetProductSourceName(const FVoxelAssetData& Data, const FVoxelAssetProduct& Product)
{
	const auto Matches = [&Product](const auto& Entry) { return Entry.Id == Product.Source; };
	if (Product.Kind == TEXT("PartMesh"))
	{
		if (const FVoxelAssetPart* Part = Data.Parts.FindByPredicate(Matches)) return Part->Name;
	}
	else if (Product.Kind == TEXT("Material"))
	{
		if (const FVoxelAssetPalette* Palette = Data.Palette.FindByPredicate(Matches))
		{
			if (!Palette->Material.IsNull() && Palette->Material.ToSoftObjectPath() == Product.Asset)
			{
				return FName(*Product.Asset.GetAssetName());
			}
			return Palette->Name;
		}
	}
	else if (Product.Kind == TEXT("Animation"))
	{
		if (const FAnimationAuthoringClip* Clip = Data.Clips.FindByPredicate(Matches)) return Clip->Name;
	}
	else if (Product.Source == Data.Id)
	{
		if (Product.Kind == TEXT("StaticMesh") || Product.Kind == TEXT("SkeletalMesh") || Product.Kind == TEXT("CombinedStaticMesh")) return Data.Name;
		if (Product.Kind == TEXT("Skeleton") && !Data.Skeleton.IsNull() && Data.Skeleton.ToSoftObjectPath() == Product.Asset)
		{
			return FName(*Product.Asset.GetAssetName());
		}
	}
	return NAME_None;
}

void FVoxelAssetBuildJob::AddProduct(UObject& InAsset, const FGuid& InSource, FName InKind, const FString& InPackageHash)
{
	FVoxelAssetProduct* Existing = Build.FindProduct(InSource, InKind);
	if (!Existing)
	{
		Existing = &Build.Products.AddDefaulted_GetRef();
	}
	Existing->Source = InSource;
	Existing->Kind = InKind;
	Existing->Asset = FSoftObjectPath(&InAsset);
	Existing->SourceName = FVoxelAssetBaker::GetProductSourceName(Data, *Existing);
	Existing->PackageHash = InPackageHash;
	KeepAlive.Emplace(&InAsset);
}

bool FVoxelAssetBuildJob::SaveProduct(UObject& InAsset, const FGuid& InSource, FName InKind)
{
	TArray<UObject*> Objects;
	Objects.Add(&InAsset);
	FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
	if (!FVoxelEditorAssetIO::Save(&InAsset, Error))
	{
		return false;
	}
	const FString Hash = FVoxelAssetBaker::PackageHash(InAsset.GetOutermost()->GetName());
	if (Hash.IsEmpty())
	{
		Error = TEXT("A saved product cannot be read for checkpoint validation.");
		return false;
	}
	AddProduct(InAsset, InSource, InKind, Hash);
	SavedHashes.Add(InAsset.GetPathName(), Hash);
	return WriteReceipt();
}

UObject* FVoxelAssetBuildJob::Reuse(UClass& InClass, const FString& InPackageName, const FGuid& InSource, FName InKind, bool& bOutFound)
{
	bOutFound = false;
	FVoxelAssetProduct* Product = Build.FindProduct(InSource, InKind);
	if (!Product)
	{
		return nullptr;
	}
	bOutFound = true;
	const FString ObjectPath = InPackageName + TEXT(".") + FPackageName::GetLongPackageAssetName(InPackageName);
	const FString* ExpectedHash = SavedHashes.Find(ObjectPath);
	if (Product->Asset.ToString() != ObjectPath || !ExpectedHash || Product->PackageHash != *ExpectedHash || *ExpectedHash != FVoxelAssetBaker::PackageHash(InPackageName))
	{
		Error = TEXT("Previously saved product changed or is missing; start a new build instead of overwriting it: ") + ObjectPath;
		return nullptr;
	}
	UObject* Object = Product->Asset.TryLoad();
	if (!Object || !Object->IsA(&InClass) || Object->GetOutermost()->IsDirty())
	{
		Error = TEXT("Previously saved product has a class conflict or unsaved edits: ") + ObjectPath;
		return nullptr;
	}
	Product->SourceName = FVoxelAssetBaker::GetProductSourceName(Data, *Product);
	KeepAlive.Emplace(Object);
	return Object;
}

UObject* FVoxelAssetBuildJob::Create(UClass& InClass, const FString& InPackageName, UObject* Template)
{
	if (FPackageName::DoesPackageExist(InPackageName) || FindPackage(nullptr, *InPackageName))
	{
		Error = TEXT("Output package already exists outside a completed checkpoint; use a new build identity: ") + InPackageName;
		return nullptr;
	}
	UPackage* Package = CreatePackage(*InPackageName);
	if (!Package)
	{
		Error = TEXT("Cannot create an output package: ") + InPackageName;
		return nullptr;
	}
	UObject* Object = NewObject<UObject>(Package, &InClass, *FPackageName::GetLongPackageAssetName(InPackageName), RF_Public | RF_Standalone | RF_Transactional, Template);
	if (!Object)
	{
		Error = TEXT("Cannot create an output asset: ") + InPackageName;
		return nullptr;
	}
	FAssetRegistryModule::AssetCreated(Object);
	KeepAlive.Emplace(Object);
	return Object;
}

void FVoxelAssetBaker::AddFoliageWind(UMaterial& InMaterial)
{
	UMaterialExpressionTextureCoordinate* UV = NewObject<UMaterialExpressionTextureCoordinate>(&InMaterial);
	UV->CoordinateIndex = 2;
	UMaterialExpressionTime* Time = NewObject<UMaterialExpressionTime>(&InMaterial);
	UMaterialExpressionWorldPosition* Position = NewObject<UMaterialExpressionWorldPosition>(&InMaterial);
	UMaterialExpressionCustom* Wind = NewObject<UMaterialExpressionCustom>(&InMaterial);
	Wind->OutputType = CMOT_Float3;
	Wind->Description = TEXT("Voxel model foliage wind");
	Wind->Code = TEXT("float a=sin(T*1.8+P.x*0.008+P.y*0.006)*UV.y*3.0; return float3(a,a*0.3,0);");
	Wind->Inputs.SetNum(3);
	Wind->Inputs[0].InputName = TEXT("UV");
	Wind->Inputs[0].Input.Connect(0, UV);
	Wind->Inputs[1].InputName = TEXT("T");
	Wind->Inputs[1].Input.Connect(0, Time);
	Wind->Inputs[2].InputName = TEXT("P");
	Wind->Inputs[2].Input.Connect(0, Position);
	auto* RestPose = NewObject<UMaterialExpressionConstant3Vector>(&InMaterial);
	RestPose->Constant = FLinearColor::Black;
	auto* WindPass = NewObject<UMaterialExpressionShadowReplace>(&InMaterial);
	WindPass->Default.Connect(0, Wind);
	WindPass->Shadow.Connect(0, RestPose);
	FMaterialExpressionCollection& Expressions = InMaterial.GetExpressionCollection();
	Expressions.AddExpression(UV);
	Expressions.AddExpression(Time);
	Expressions.AddExpression(Position);
	Expressions.AddExpression(Wind);
	Expressions.AddExpression(RestPose);
	Expressions.AddExpression(WindPass);
	InMaterial.GetEditorOnlyData()->WorldPositionOffset.Connect(0, WindPass);
	InMaterial.TwoSided = true;
}

UMaterialInterface* FVoxelAssetBaker::CreateMaterial(const FVoxelAssetPalette& InPalette, UObject* InOuter, FName InName,
	bool bInPersistent, FString& OutError, bool bInFoliageWind)
{
	if (!InPalette.Material.IsNull())
	{
		UMaterialInterface* Existing = InPalette.Material.LoadSynchronous();
		if (!Existing)
		{
			OutError = TEXT("Configured palette material could not be loaded.");
		}
		return Existing;
	}
	UObject* Outer = InOuter ? InOuter : GetTransientPackage();
	const EObjectFlags Flags = bInPersistent ? RF_Public | RF_Standalone | RF_Transactional : RF_Transient;
	UMaterial* Material = NewObject<UMaterial>(Outer, InName, Flags);
	if (!Material)
	{
		OutError = TEXT("Cannot create a palette material.");
		return nullptr;
	}
	UMaterialExpressionVertexColor* Color = NewObject<UMaterialExpressionVertexColor>(Material);
	Material->GetExpressionCollection().AddExpression(Color);
	Material->GetEditorOnlyData()->BaseColor.Expression = Color;
	Material->GetEditorOnlyData()->Roughness.UseConstant = true;
	Material->GetEditorOnlyData()->Roughness.Constant = InPalette.Roughness;
	Material->GetEditorOnlyData()->Metallic.UseConstant = true;
	Material->GetEditorOnlyData()->Metallic.Constant = InPalette.Surface == EVoxelAssetSurface::Metal ? 1.0f : InPalette.Metallic;
	if (InPalette.Surface == EVoxelAssetSurface::Emissive || InPalette.Emissive > 0.0f)
	{
		UMaterialExpressionScalarParameter* Intensity = NewObject<UMaterialExpressionScalarParameter>(Material);
		Intensity->ParameterName = TEXT("EmissiveIntensity");
		Intensity->DefaultValue = InPalette.Emissive;
		UMaterialExpressionMultiply* Emission = NewObject<UMaterialExpressionMultiply>(Material);
		Emission->A.Expression = Color;
		Emission->B.Expression = Intensity;
		Material->GetExpressionCollection().AddExpression(Intensity);
		Material->GetExpressionCollection().AddExpression(Emission);
		Material->GetEditorOnlyData()->EmissiveColor.Expression = Emission;
	}
	if (InPalette.Surface == EVoxelAssetSurface::Translucent)
	{
		Material->BlendMode = BLEND_Translucent;
		Material->TwoSided = true;
		Material->GetEditorOnlyData()->Opacity.Expression = Color;
		Material->GetEditorOnlyData()->Opacity.OutputIndex = 4;
	}
	if (bInFoliageWind)
	{
		AddFoliageWind(*Material);
	}
	Material->SetUsageByFlag(MATUSAGE_SkeletalMesh, true);
	Material->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);
	Material->PostEditChange();
	OutError.Reset();
	return Material;
}

bool FVoxelAssetBuildJob::BuildMaterials()
{
	TSet<FGuid> UsedPalettes;
	for (const FVoxelAssetPart& Part : Data.Parts)
	{
		for (const FVoxelAssetCell& Cell : Part.Cells)
		{
			UsedPalettes.Add(Cell.Palette);
		}
		for (const FVoxelAssetCuboid& Voxel : Part.Cuboids)
		{
			UsedPalettes.Add(Voxel.Palette);
		}
	}
	TArray<const FVoxelAssetPalette*> Palettes;
	for (const FVoxelAssetPalette& Palette : Data.Palette)
	{
		if (UsedPalettes.Contains(Palette.Id)) Palettes.Add(&Palette);
	}
	Palettes.Sort([](const FVoxelAssetPalette& Left, const FVoxelAssetPalette& Right)
	{
		return Left.Id.ToString(EGuidFormats::Digits) < Right.Id.ToString(EGuidFormats::Digits);
	});
	TArray<const FVoxelAssetPalette*> Representatives;
	for (const FVoxelAssetPalette* Entry : Palettes)
	{
		const FVoxelAssetPalette& Palette = *Entry;
		if (!Step(LOCTEXT("Materials", "Build materials")))
		{
			return false;
		}
		const FVoxelAssetPalette* const* Match = Representatives.FindByPredicate([&Palette](const FVoxelAssetPalette* Other)
		{
			if (!Palette.Material.IsNull() || !Other->Material.IsNull())
			{
				return !Palette.Material.IsNull() && Palette.Material == Other->Material;
			}
			return Palette.Surface == Other->Surface && Palette.Roughness == Other->Roughness &&
				Palette.Metallic == Other->Metallic && Palette.Emissive == Other->Emissive;
		});
		if (Match)
		{
			Materials.Add(Palette.Id, Materials.FindChecked((*Match)->Id));
			continue;
		}
		UMaterialInterface* Material = nullptr;
		if (!Palette.Material.IsNull())
		{
			Material = Palette.Material.LoadSynchronous();
			if (!Material || Material->GetOutermost()->IsDirty())
			{
				Error = TEXT("A palette references a missing material or one with unsaved changes.");
				return false;
			}
			if (!Data.Bones.IsEmpty() && !Material->GetUsageByFlag(MATUSAGE_SkeletalMesh))
			{
				Error = TEXT("A reused material needs skeletal mesh usage configured and saved explicitly before building.");
				return false;
			}
			if (UsesStaticFoliageWind(Data) &&
				(!Material->GetUsageByFlag(MATUSAGE_InstancedStaticMeshes) ||
				 !Material->GetMaterial()->GetEditorOnlyData()->WorldPositionOffset.Expression))
			{
				Error = TEXT("A reused foliage material must support instanced static meshes and provide its own foliage wind.");
				return false;
			}
			AddProduct(*Material, Palette.Id, TEXT("Material"));
		}
		else
		{
			const FString PackageName = AssetPath(Data.Paths.Materials, TEXT("M_"), Palette.Name, Palette.Id);
			bool bFound = false;
			Material = Cast<UMaterialInterface>(Reuse(*UMaterial::StaticClass(), PackageName, Palette.Id, TEXT("Material"), bFound));
			if (bFound && !Material)
			{
				return false;
			}
			if (!bFound)
			{
				if (FPackageName::DoesPackageExist(PackageName) || FindPackage(nullptr, *PackageName))
				{
					Error = TEXT("Material destination already exists; choose a new build identity.");
					return false;
				}
				UPackage* Package = CreatePackage(*PackageName);
				if (!Package)
				{
					Error = TEXT("Cannot create the material output package.");
					return false;
				}
				Material = FVoxelAssetBaker::CreateMaterial(Palette, Package, *FPackageName::GetLongPackageAssetName(PackageName),
					true, Error, UsesStaticFoliageWind(Data));
				if (!Material)
				{
					return false;
				}
				KeepAlive.Emplace(Material);
				FAssetRegistryModule::AssetCreated(Material);
				if (!SaveProduct(*Material, Palette.Id, TEXT("Material")))
				{
					return false;
				}
			}
		}
		Materials.Add(Palette.Id, Material);
		Representatives.Add(&Palette);
	}
	return true;
}

bool FVoxelAssetBuildJob::GenerateMesh(FVoxelAssetMeshResult& OutMesh, const FGuid& InPart, bool bInIncludeSeparate)
{
	struct FCalculation
	{
		FVoxelAssetMeshResult Mesh;
		FString Error;
		bool bSucceeded = false;
	};
	TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
	const FVoxelAssetData* Snapshot = &Data;
	TFuture<FCalculation> Future = Async(EAsyncExecution::ThreadPool, [Snapshot, Cancellation, InPart, bInIncludeSeparate]()
	{
		FCalculation Calculation;
		Calculation.bSucceeded = FVoxelAssetMesh::Build(*Snapshot, Calculation.Mesh, Calculation.Error, &Cancellation.Get(), InPart, bInIncludeSeparate);
		return Calculation;
	});
	while (!Future.WaitFor(FTimespan::FromMilliseconds(10)))
	{
		Progress.EnterProgressFrame(0.0f, LOCTEXT("Geometry", "Build surface geometry"));
		if (IsCancelled())
		{
			Cancellation->Store(true);
		}
	}
	FCalculation Result = Future.Get();
	if (Cancellation->Load() || IsCancelled())
	{
		return false;
	}
	if (!Result.bSucceeded)
	{
		Error = MoveTemp(Result.Error);
		return false;
	}
	OutMesh = MoveTemp(Result.Mesh);
	return true;
}

bool FVoxelAssetBuildJob::Describe(const FVoxelAssetMeshResult& InMesh, FMeshDescription& OutDescription, TArray<UMaterialInterface*>& OutMaterials, TArray<FName>& OutSlotNames, bool bInSkinned)
{
	OutDescription.Empty();
	FStaticMeshAttributes StaticAttributes(OutDescription);
	StaticAttributes.Register();
	FSkeletalMeshAttributes SkeletalAttributes(OutDescription);
	if (bInSkinned)
	{
		SkeletalAttributes.Register();
		for (int32 BoneIndex = 0; BoneIndex < ReferenceSkeleton.GetRawBoneNum(); ++BoneIndex)
		{
			const FBoneID BoneId = SkeletalAttributes.CreateBone();
			SkeletalAttributes.GetBoneNames()[BoneId] = ReferenceSkeleton.GetBoneName(BoneIndex);
			SkeletalAttributes.GetBoneParentIndices()[BoneId] = ReferenceSkeleton.GetParentIndex(BoneIndex);
			SkeletalAttributes.GetBonePoses()[BoneId] = ReferenceSkeleton.GetRefBonePose()[BoneIndex];
		}
	}
	auto Positions = StaticAttributes.GetVertexPositions();
	auto Normals = StaticAttributes.GetVertexInstanceNormals();
	auto Tangents = StaticAttributes.GetVertexInstanceTangents();
	auto Signs = StaticAttributes.GetVertexInstanceBinormalSigns();
	auto Colors = StaticAttributes.GetVertexInstanceColors();
	auto UVs = StaticAttributes.GetVertexInstanceUVs();
	const bool bBakeFoliageWind = UsesStaticFoliageWind(Data) && !bInSkinned;
	const double MeshHeight = InMesh.Bounds.Max.Z - InMesh.Bounds.Min.Z;
	UVs.SetNumChannels(bBakeFoliageWind ? 3 : 1);
	OutMaterials.Reset();
	OutSlotNames.Reset();
	TMap<UMaterialInterface*, FPolygonGroupID> MaterialGroups;
	for (const FVoxelAssetMeshSection& Section : InMesh.Sections)
	{
		UMaterialInterface* const* Material = Materials.Find(Section.Palette);
		if (!Material || Section.Positions.Num() != Section.Normals.Num() || Section.Positions.Num() != Section.UVs.Num() || Section.Positions.Num() != Section.Colors.Num() || Section.Indices.Num() % 3 != 0 || (bInSkinned && Section.Positions.Num() != Section.Weights.Num()))
		{
			Error = TEXT("Generated mesh attributes or palette material are inconsistent.");
			return false;
		}
		FPolygonGroupID* ExistingGroup = MaterialGroups.Find(*Material);
		FPolygonGroupID Group;
		if (ExistingGroup)
		{
			Group = *ExistingGroup;
		}
		else
		{
			const FName SlotName(*Section.Palette.ToString(EGuidFormats::Digits));
			Group = OutDescription.CreatePolygonGroup();
			StaticAttributes.GetPolygonGroupMaterialSlotNames()[Group] = SlotName;
			OutMaterials.Add(*Material);
			OutSlotNames.Add(SlotName);
			MaterialGroups.Add(*Material, Group);
		}
		TArray<FVertexID> Vertices;
		Vertices.Reserve(Section.Positions.Num());
		for (int32 VertexIndex = 0; VertexIndex < Section.Positions.Num(); ++VertexIndex)
		{
			const FVertexID Vertex = OutDescription.CreateVertex();
			Vertices.Add(Vertex);
			Positions[Vertex] = FVector3f(Section.Positions[VertexIndex]);
			if (bInSkinned)
			{
				TArray<UE::AnimationCore::FBoneWeight> Weights;
				for (const FVoxelAssetWeight& Weight : Section.Weights[VertexIndex])
				{
					const int32* Bone = ExportBoneIndices.Find(Weight.Bone);
					if (!Bone || !FMath::IsFinite(Weight.Weight) || Weight.Weight <= 0.0f)
					{
						Error = TEXT("Skin weight references an invalid bone or value.");
						return false;
					}
					Weights.Emplace(*Bone, Weight.Weight);
				}
				if (Weights.IsEmpty())
				{
					Error = TEXT("A visible mesh vertex is unbound. Supply skin weights before building.");
					return false;
				}
				SkeletalAttributes.GetVertexSkinWeights(NAME_None).Set(Vertex, MakeArrayView(Weights), UE::AnimationCore::FBoneWeightsSettings());
			}
		}
		for (int32 TriangleIndex = 0; TriangleIndex < Section.Indices.Num(); TriangleIndex += 3)
		{
			const int32 First = Section.Indices[TriangleIndex];
			const int32 Second = Section.Indices[TriangleIndex + 1];
			const int32 Third = Section.Indices[TriangleIndex + 2];
			if (!Vertices.IsValidIndex(First) || !Vertices.IsValidIndex(Second) || !Vertices.IsValidIndex(Third))
			{
				Error = TEXT("Generated mesh index is outside the vertex array.");
				return false;
			}
			const FVector Edge1 = Section.Positions[Second] - Section.Positions[First];
			const FVector Edge2 = Section.Positions[Third] - Section.Positions[First];
			const FVector2D Delta1 = Section.UVs[Second] - Section.UVs[First];
			const FVector2D Delta2 = Section.UVs[Third] - Section.UVs[First];
			const double Determinant = Delta1.X * Delta2.Y - Delta1.Y * Delta2.X;
			if (!FMath::IsFinite(Determinant) || FMath::Abs(Determinant) <= UE_SMALL_NUMBER)
			{
				Error = TEXT("Generated mesh has degenerate surface UVs.");
				return false;
			}
			const FVector RawTangent = (Edge1 * Delta2.Y - Edge2 * Delta1.Y) / Determinant;
			const FVector RawBitangent = (Edge2 * Delta1.X - Edge1 * Delta2.X) / Determinant;
			TArray<FVertexInstanceID> Corners;
			for (int32 CornerIndex = 0; CornerIndex < 3; ++CornerIndex)
			{
				const int32 Index = Section.Indices[TriangleIndex + CornerIndex];
				const FVertexInstanceID Corner = OutDescription.CreateVertexInstance(Vertices[Index]);
				Corners.Add(Corner);
				const FVector Normal = Section.Normals[Index].GetSafeNormal();
				if (Normal.IsNearlyZero() || Normal.ContainsNaN())
				{
					Error = TEXT("Generated mesh has an invalid surface normal.");
					return false;
				}
				Normals[Corner] = FVector3f(Normal);
				const FVector Tangent = FVector::VectorPlaneProject(RawTangent, Normal).GetSafeNormal();
				if (Tangent.IsNearlyZero() || Tangent.ContainsNaN())
				{
					Error = TEXT("Generated mesh has a degenerate tangent frame.");
					return false;
				}
				Tangents[Corner] = FVector3f(Tangent);
				Signs[Corner] = FVector::DotProduct(FVector::CrossProduct(Normal, Tangent), RawBitangent) < 0.0 ? -1.0f : 1.0f;
				// Static mesh building converts description colors to sRGB bytes. Preserve
				// the linear vertex bytes used by the procedural authoring preview.
				const FLinearColor Color = bInSkinned ? Section.Colors[Index] :
					FLinearColor(Section.Colors[Index].ToFColor(false));
				Colors[Corner] = FVector4f(Color.R, Color.G, Color.B, Color.A);
				UVs.Set(Corner, 0, FVector2f(Section.UVs[Index]));
				if (bBakeFoliageWind)
				{
					const float HeightWeight = MeshHeight > UE_SMALL_NUMBER ?
						FMath::Clamp((Section.Positions[Index].Z - InMesh.Bounds.Min.Z) / MeshHeight, 0.0, 1.0) : 0.0;
					UVs.Set(Corner, 2, FVector2f(0.0f, HeightWeight));
				}
			}
			OutDescription.CreatePolygon(Group, Corners);
		}
	}
	if (OutDescription.Triangles().Num() == 0)
	{
		Error = TEXT("The selected content has no visible surface.");
		return false;
	}
	return true;
}

bool FVoxelAssetBuildJob::ModelTransform(const FGuid& InPart, const FGuid& InBone, const FTransform& InLocal, FTransform& OutModel) const
{
	OutModel = InLocal;
	if (InBone.IsValid())
	{
		const int32* BoneIndex = Rig.Indices.Find(InBone);
		if (!BoneIndex || !ReferenceComponent.IsValidIndex(*BoneIndex))
		{
			Error = TEXT("Socket or collision references a missing bone.");
			return false;
		}
		OutModel = InLocal * ReferenceComponent[*BoneIndex];
	}
	else if (InPart.IsValid())
	{
		const FTransform* PartTransform = PartTransforms.Find(InPart);
		if (!PartTransform)
		{
			Error = TEXT("Socket or collision references a missing part.");
			return false;
		}
		OutModel = InLocal * *PartTransform;
	}
	if (!FAnimationAuthoring::IsFiniteTransform(OutModel))
	{
		Error = TEXT("Socket or collision model transform exceeds the supported range.");
		return false;
	}
	return true;
}

bool FVoxelAssetBuildJob::SetStaticCollision(UStaticMesh& InMesh, const FGuid& InOnlyPart, bool bInIncludeSeparate)
{
	InMesh.CreateBodySetup();
	UBodySetup* Body = InMesh.GetBodySetup();
	if (!Body)
	{
		Error = TEXT("Cannot create static collision body.");
		return false;
	}
	Body->CollisionTraceFlag = CTF_UseSimpleAsComplex;
	for (const FVoxelAssetCollision& Collision : Data.Collision)
	{
		if (InOnlyPart.IsValid() && Collision.Part != InOnlyPart)
		{
			continue;
		}
		if (!InOnlyPart.IsValid() && Collision.Part.IsValid())
		{
			const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&Collision](const FVoxelAssetPart& Entry) { return Entry.Id == Collision.Part; });
			if (!Part || !IsPartVisible(Part->Id) || (Part->bSeparateMesh && !bInIncludeSeparate))
			{
				continue;
			}
		}
		FTransform Transform;
		if (!ModelTransform(Collision.Part, Collision.Bone, Collision.LocalTransform, Transform))
		{
			return false;
		}
		if (InOnlyPart.IsValid())
		{
			const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&InOnlyPart](const FVoxelAssetPart& Entry) { return Entry.Id == InOnlyPart; });
			if (!Part) { Error = TEXT("Collision part is unavailable."); return false; }
			Transform = Transform.GetRelativeTransform(FVoxelAssetMesh::PartPivotTransform(*Part, PartTransforms.FindChecked(InOnlyPart)));
		}
		if (!AssetStaticMeshAttachments::AddCollisionBox(*Body, Collision.Name, Collision.ExtentCm, Transform, Error))
		{
			return false;
		}
	}
	Body->InvalidatePhysicsData();
	Body->CreatePhysicsMeshes();
	return true;
}

bool FVoxelAssetBuildJob::SetStaticSockets(UStaticMesh& InMesh, const FGuid& InOnlyPart, bool bInIncludeSeparate)
{
	for (const FVoxelAssetSocket& Source : Data.Sockets)
	{
		if (InOnlyPart.IsValid() && Source.Part != InOnlyPart)
		{
			continue;
		}
		if (!InOnlyPart.IsValid() && Source.Part.IsValid())
		{
			const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&Source](const FVoxelAssetPart& Entry) { return Entry.Id == Source.Part; });
			if (!Part || !IsPartVisible(Part->Id) || (Part->bSeparateMesh && !bInIncludeSeparate))
			{
				continue;
			}
		}
		FTransform Transform;
		if (!ModelTransform(Source.Part, Source.Bone, Source.LocalTransform, Transform))
		{
			return false;
		}
		if (InOnlyPart.IsValid())
		{
			const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&InOnlyPart](const FVoxelAssetPart& Entry) { return Entry.Id == InOnlyPart; });
			if (!Part) { Error = TEXT("Socket part is unavailable."); return false; }
			Transform = Transform.GetRelativeTransform(FVoxelAssetMesh::PartPivotTransform(*Part, PartTransforms.FindChecked(InOnlyPart)));
		}
		if (!AssetStaticMeshAttachments::AddSocket(InMesh, Source.Name, Transform, Error))
		{
			return false;
		}
	}
	return true;
}

bool FVoxelAssetBuildJob::BuildStaticMesh(const FVoxelAssetMeshResult& InMesh, const FGuid& InSource, FName InName, FName InKind, const FGuid& InOnlyPart, UStaticMesh*& OutMesh, bool bPreview)
{
	OutMesh = nullptr;
	const FString PackageName = AssetPath(Data.Paths.Meshes, TEXT("SM_"), InName, InSource);
	bool bFound = false;
	if (!bPreview) OutMesh = Cast<UStaticMesh>(Reuse(*UStaticMesh::StaticClass(), PackageName, InSource, InKind, bFound));
	if (bFound)
	{
		return OutMesh != nullptr;
	}
	FMeshDescription Description;
	TArray<UMaterialInterface*> Interfaces;
	TArray<FName> SlotNames;
	if (!Describe(InMesh, Description, Interfaces, SlotNames, false))
	{
		return false;
	}
	OutMesh = bPreview ? NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient)
		: Cast<UStaticMesh>(Create(*UStaticMesh::StaticClass(), PackageName));
	if (!OutMesh)
	{
		return false;
	}
	if (!FVoxelAssetGeometryTools::ValidateLOD(Data.LOD, Error))
	{
		return false;
	}
	FMeshBuildSettings Settings;
	Settings.bRecomputeNormals = false;
	Settings.bRecomputeTangents = false;
	Settings.bGenerateLightmapUVs = true;
	Settings.SrcLightmapIndex = 0;
	Settings.DstLightmapIndex = 1;
	OutMesh->SetLightMapCoordinateIndex(1);
	for (int32 MaterialIndex = 0; MaterialIndex < Interfaces.Num(); ++MaterialIndex)
	{
		OutMesh->GetStaticMaterials().Emplace(Interfaces[MaterialIndex], SlotNames[MaterialIndex]);
	}
	const int32 BaseTriangleCount = Description.Triangles().Num();
	if (!AssetStaticMeshBuild::SetSource(*OutMesh, MoveTemp(Description), Data.LOD.Levels, Settings, Error))
	{
		return false;
	}
	if (UsesStaticFoliageWind(Data) && !Data.LOD.Levels.IsEmpty())
	{
		FMeshReductionSettings& Farthest = OutMesh->GetSourceModel(Data.LOD.Levels.Num()).ReductionSettings;
		if (FMath::CeilToInt(BaseTriangleCount * Farthest.PercentTriangles) < 64)
		{
			// UE's triangle criterion clamps the target to 64. The farthest foliage LOD can
			// use the same attribute-aware reducer's vertex criterion for small models.
			Farthest.TerminationCriterion = EStaticMeshReductionTerimationCriterion::Vertices;
			Farthest.PercentVertices = Farthest.PercentTriangles;
		}
	}
	KeepAlive.Emplace(OutMesh);
	const bool bIncludeSeparate = InKind == TEXT("CombinedStaticMesh");
	if (!bPreview && (!SetStaticCollision(*OutMesh, InOnlyPart, bIncludeSeparate) || !SetStaticSockets(*OutMesh, InOnlyPart, bIncludeSeparate)))
	{
		return false;
	}
	if (!AssetStaticMeshBuild::Build(*OutMesh, Error))
	{
		return false;
	}
	const FStaticMeshRenderData* RenderData = OutMesh->GetRenderData();
	for (int32 LODIndex = 0; LODIndex < RenderData->LODResources.Num(); ++LODIndex)
	{
		const FStaticMeshLODResources& LOD = RenderData->LODResources[LODIndex];
		Build.Warnings.Add(FString::Printf(TEXT("%s LOD%d: %u triangles, %d sections."), *InName.ToString(), LODIndex, LOD.GetNumTriangles(), LOD.Sections.Num()));
	}
	return bPreview || SaveProduct(*OutMesh, InSource, InKind);
}

bool FVoxelAssetBuildJob::BuildReferenceSkeleton(bool bPreview)
{
	if (Rig.Bones.IsEmpty())
	{
		Error = TEXT("Skeletal output requires a nonempty rig.");
		return false;
	}
	if (!bPreview && !Data.Skeleton.IsNull())
	{
		Skeleton = Data.Skeleton.LoadSynchronous();
		if (!Skeleton || Skeleton->GetOutermost()->IsDirty())
		{
			Error = TEXT("Configured skeleton is missing or has unsaved changes.");
			return false;
		}
		// Shared skeletons are read-only. Their owner must supply the requested slots.
		if (!AssetMontageSlots::Validate(Skeleton, Data.MontageSlotGroups, Error)) return false;
		const FReferenceSkeleton& Existing = Skeleton->GetReferenceSkeleton();
		if (Existing.GetRawBoneNum() != Rig.Bones.Num())
		{
			Error = TEXT("Reused skeleton bone count differs. Import its rig or retarget explicitly outside this build.");
			return false;
		}
		for (const FAnimationAuthoringBone& Bone : Rig.Bones)
		{
			const int32 ExistingIndex = Existing.FindBoneIndex(Bone.Name);
			const int32* Parent = Rig.Indices.Find(Bone.Parent);
			const FName ParentName = Parent ? Rig.Bones[*Parent].Name : NAME_None;
			const int32 ExistingParent = ExistingIndex == INDEX_NONE ? INDEX_NONE : Existing.GetParentIndex(ExistingIndex);
			const FName ExistingParentName = ExistingParent == INDEX_NONE ? NAME_None : Existing.GetBoneName(ExistingParent);
			if (ExistingIndex == INDEX_NONE || ExistingParentName != ParentName || !Existing.GetRefBonePose()[ExistingIndex].Equals(Bone.LocalTransform, 0.001))
			{
				Error = TEXT("Reused skeleton name, hierarchy or reference pose is incompatible: ") + Bone.Name.ToString();
				return false;
			}
			ExportBoneIndices.Add(Bone.Id, ExistingIndex);
		}
		ReferenceSkeleton = Existing;
		AddProduct(*Skeleton, Data.Id, TEXT("Skeleton"));
		return true;
	}
	bOwnSkeleton = true;
	const FString PackageName = AssetPath(Data.Paths.Meshes, TEXT("SKEL_"), Data.Name);
	bool bFound = false;
	if (!bPreview) Skeleton = Cast<USkeleton>(Reuse(*USkeleton::StaticClass(), PackageName, Data.Id, TEXT("Skeleton"), bFound));
	if (bFound && !Skeleton)
	{
		return false;
	}
	if (!bFound)
	{
		Skeleton = bPreview ? NewObject<USkeleton>(GetTransientPackage(), NAME_None, RF_Transient)
			: Cast<USkeleton>(Create(*USkeleton::StaticClass(), PackageName));
		if (!Skeleton)
		{
			return false;
		}
	}
	KeepAlive.Emplace(Skeleton);
	FReferenceSkeletonModifier Modifier(ReferenceSkeleton, Skeleton);
	for (const int32 BoneIndex : Rig.Order)
	{
		const FAnimationAuthoringBone& Bone = Rig.Bones[BoneIndex];
		const int32* Parent = ExportBoneIndices.Find(Bone.Parent);
		const int32 ExportIndex = ReferenceSkeleton.GetRawBoneNum();
		Modifier.Add(FMeshBoneInfo(Bone.Name, Bone.Name.ToString(), Parent ? *Parent : INDEX_NONE), Bone.LocalTransform, false);
		ExportBoneIndices.Add(Bone.Id, ExportIndex);
	}
	return true;
}

bool FVoxelAssetBuildJob::SetSkeletalSockets()
{
	for (const FVoxelAssetSocket& Source : Data.Sockets)
	{
		if (Source.Part.IsValid() && !IsPartVisible(Source.Part))
		{
			continue;
		}
		const int32* BoundIndex = Rig.Indices.Find(Source.Bone);
		const int32 BoneIndex = BoundIndex ? *BoundIndex : Rig.Order[0];
		FTransform Model;
		if (!ModelTransform(Source.Part, Source.Bone, Source.LocalTransform, Model))
		{
			return false;
		}
		const FTransform Local = Model.GetRelativeTransform(ReferenceComponent[BoneIndex]);
		if (!FAnimationAuthoring::IsFiniteTransform(Local))
		{
			Error = TEXT("Skeletal socket relative transform exceeds the supported range.");
			return false;
		}
		USkeletalMeshSocket* Socket = NewObject<USkeletalMeshSocket>(SkeletalMesh, NAME_None, RF_Transactional);
		Socket->SocketName = Source.Name;
		Socket->BoneName = Rig.Bones[BoneIndex].Name;
		Socket->RelativeLocation = Local.GetTranslation();
		Socket->RelativeRotation = Local.Rotator();
		Socket->RelativeScale = Local.GetScale3D();
		SkeletalMesh->AddSocket(Socket, false);
	}
	return true;
}

bool FVoxelAssetBuildJob::BuildPhysics()
{
	if (!Step(LOCTEXT("Physics", "Build skeletal collision")))
	{
		return false;
	}
	const FString PackageName = AssetPath(Data.Paths.Meshes, TEXT("PHYS_"), Data.Name);
	bool bFound = false;
	UPhysicsAsset* Physics = Cast<UPhysicsAsset>(Reuse(*UPhysicsAsset::StaticClass(), PackageName, Data.Id, TEXT("PhysicsAsset"), bFound));
	if (bFound && !Physics)
	{
		return false;
	}
	if (!bFound)
	{
		Physics = Cast<UPhysicsAsset>(Create(*UPhysicsAsset::StaticClass(), PackageName));
		if (!Physics)
		{
			return false;
		}
		TMap<FName, USkeletalBodySetup*> Bodies;
		for (const FVoxelAssetCollision& Collision : Data.Collision)
		{
			if (Collision.Part.IsValid() && !IsPartVisible(Collision.Part))
			{
				continue;
			}
			const int32* BoundIndex = Rig.Indices.Find(Collision.Bone);
			const int32 BoneIndex = BoundIndex ? *BoundIndex : Rig.Order[0];
			FTransform Model;
			if (!ModelTransform(Collision.Part, Collision.Bone, Collision.LocalTransform, Model))
			{
				return false;
			}
			const FTransform Local = Model.GetRelativeTransform(ReferenceComponent[BoneIndex]);
			const FName BoneName = Rig.Bones[BoneIndex].Name;
			USkeletalBodySetup*& Body = Bodies.FindOrAdd(BoneName);
			if (!Body)
			{
				Body = NewObject<USkeletalBodySetup>(Physics, NAME_None, RF_Transactional);
				Body->BoneName = BoneName;
				Body->PhysicsType = PhysType_Kinematic;
				Body->CollisionTraceFlag = CTF_UseSimpleAsComplex;
				Physics->SkeletalBodySetups.Add(Body);
			}
			FKBoxElem Box;
			Box.SetName(Collision.Name);
			Box.Center = Local.GetTranslation();
			Box.Rotation = Local.Rotator();
			const FVector Size = Collision.ExtentCm * Local.GetScale3D().GetAbs() * 2.0;
			if (!FAnimationAuthoring::IsFiniteTransform(Local) || Size.ContainsNaN() || Size.GetMin() <= 0.0 || Size.GetMax() > TNumericLimits<float>::Max())
			{
				Error = TEXT("Skeletal collision dimensions exceed the supported range.");
				return false;
			}
			Box.X = Size.X;
			Box.Y = Size.Y;
			Box.Z = Size.Z;
			Body->AggGeom.BoxElems.Add(Box);
		}
		for (const TPair<FName, USkeletalBodySetup*>& Entry : Bodies)
		{
			Entry.Value->InvalidatePhysicsData();
			Entry.Value->CreatePhysicsMeshes();
		}
		Physics->UpdateBodySetupIndexMap();
		Physics->UpdateBoundsBodiesArray();
		Physics->SetPreviewMesh(SkeletalMesh, false);
		if (Data.Collision.IsEmpty())
		{
			Build.Warnings.AddUnique(TEXT("PhysicsAsset contains no collision bodies; author collision before using hit detection."));
		}
		Build.Warnings.AddUnique(TEXT("Physics bodies are kinematic. Ragdoll constraints are not authored by this content format."));
		if (!SaveProduct(*Physics, Data.Id, TEXT("PhysicsAsset")))
		{
			return false;
		}
	}
	SkeletalMesh->SetPhysicsAsset(Physics);
	return true;
}

bool FVoxelAssetBuildJob::BuildSkeletalMesh(const FVoxelAssetMeshResult& InMesh, bool bPreview)
{
	if (!BuildReferenceSkeleton() || !Step(LOCTEXT("Skeleton", "Build skinned mesh")))
	{
		return false;
	}
	const FString PackageName = AssetPath(Data.Paths.Meshes, TEXT("SK_"), Data.Name);
	bool bFound = false;
	if (!bPreview) SkeletalMesh = Cast<USkeletalMesh>(Reuse(*USkeletalMesh::StaticClass(), PackageName, Data.Id, TEXT("SkeletalMesh"), bFound));
	if (bFound)
	{
		if (!SkeletalMesh)
		{
			return false;
		}
		bool bPhysicsFound = false;
		UPhysicsAsset* Physics = Cast<UPhysicsAsset>(Reuse(*UPhysicsAsset::StaticClass(), AssetPath(Data.Paths.Meshes, TEXT("PHYS_"), Data.Name), Data.Id, TEXT("PhysicsAsset"), bPhysicsFound));
		if (!bPhysicsFound || !Physics || SkeletalMesh->GetSkeleton() != Skeleton || SkeletalMesh->GetPhysicsAsset() != Physics)
		{
			if (Error.IsEmpty())
			{
				Error = TEXT("Saved skeletal products have a missing or inconsistent dependency.");
			}
			return false;
		}
		if (!Data.LOD.Levels.IsEmpty() && SkeletalMesh->GetLODNum() != Data.LOD.Levels.Num() + 1)
		{
			Error = TEXT("The resumed skeletal build is missing the configured LOD levels.");
			return false;
		}
		return true;
	}
	FMeshDescription Description;
	TArray<UMaterialInterface*> Interfaces;
	TArray<FName> SlotNames;
	if (!Describe(InMesh, Description, Interfaces, SlotNames, true))
	{
		return false;
	}
	SkeletalMesh = bPreview ? NewObject<USkeletalMesh>(GetTransientPackage(), NAME_None, RF_Transient)
		: Cast<USkeletalMesh>(Create(*USkeletalMesh::StaticClass(), PackageName));
	if (!SkeletalMesh)
	{
		return false;
	}
	KeepAlive.Emplace(SkeletalMesh);
	TArray<FSkeletalMaterial> SkeletalMaterials;
	for (int32 Index = 0; Index < Interfaces.Num(); ++Index)
	{
		FSkeletalMaterial& Material = SkeletalMaterials.AddDefaulted_GetRef();
		Material.MaterialInterface = Interfaces[Index];
		Material.MaterialSlotName = SlotNames[Index];
		Material.ImportedMaterialSlotName = SlotNames[Index];
	}
	TArray<const FMeshDescription*> Descriptions;
	Descriptions.Add(&Description);
	if (!FStaticToSkeletalMeshConverter::InitializeSkeletalMeshFromMeshDescriptions(SkeletalMesh, Descriptions, SkeletalMaterials, ReferenceSkeleton, false, false, true))
	{
		Error = TEXT("Skeletal mesh conversion failed. The incomplete package is not published; retry with a new build identity.");
		return false;
	}
	SkeletalMesh->SetSkeleton(Skeleton);
	SkeletalMesh->SetHasVertexColors(true);
	SkeletalMesh->SetVertexColorGuid(FGuid::NewGuid());
	if (bOwnSkeleton && Skeleton->GetReferenceSkeleton().GetRawBoneNum() == 0)
	{
		if (!Skeleton->MergeAllBonesToBoneTree(SkeletalMesh, false))
		{
			Error = TEXT("Cannot populate the newly generated skeleton.");
			return false;
		}
		if (!bPreview)
		{
			Skeleton->RegisterSlotNode(TEXT("DefaultSlot"));
			for (const auto& Slot : Data.MontageSlotGroups)
			{
				if (Slot.Key.IsNone() || Slot.Value.IsNone())
				{
					Error = TEXT("Give every montage slot and group a name.");
					return false;
				}
				Skeleton->SetSlotGroupName(Slot.Key, Slot.Value);
			}
			for (const FAnimationAuthoringClip& Clip : Data.Clips)
			{
				if (!Clip.bIncludeInBuild)
				{
					continue;
				}
				for (const FAnimationAuthoringMarker& Marker : Clip.Markers)
				{
					Skeleton->AddNewAnimationNotify(Marker.Name);
				}
			}
			if (!SaveProduct(*Skeleton, Data.Id, TEXT("Skeleton")))
			{
				return false;
			}
		}
	}
	if (!bPreview && (!SetSkeletalSockets() || !BuildPhysics()))
	{
		return false;
	}
	SkeletalMesh->PostEditChange();
	if (!Data.LOD.Levels.IsEmpty())
	{
		FAssetMeshLODSettings Settings;
		Settings.Levels = Data.LOD.Levels;
		if (!AssetAuthoringMeshLOD::Apply(*SkeletalMesh, Settings, Error))
		{
			return false;
		}
	}
	if (bPreview)
	{
		const TArray<UObject*> MeshObjects{SkeletalMesh};
		FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
		return true;
	}
	return SaveProduct(*SkeletalMesh, Data.Id, TEXT("SkeletalMesh"));
}

bool FVoxelAssetBuildJob::BuildRuntimeIKRig()
{
	const FScopedExternalAssetVisibility Visibility(Data.Paths.Meshes);
	const FString RigPath = AssetPath(Data.Paths.Animations, TEXT("IK_Runtime_"), Data.Name, Data.Id);
	bool bFound = false;
	UIKRigDefinition* RuntimeRig = Cast<UIKRigDefinition>(Reuse(*UIKRigDefinition::StaticClass(), RigPath, Data.Id, TEXT("RuntimeIKRig"), bFound));
	if (bFound)
	{
		if (!RuntimeRig || RuntimeRig->GetPreviewMesh() == SkeletalMesh) return RuntimeRig != nullptr;
		Error = TEXT("The saved runtime IK checkpoint uses a different skeletal mesh. Start a new build.");
		return false;
	}
	RuntimeRig = Cast<UIKRigDefinition>(Create(*UIKRigDefinition::StaticClass(), RigPath));
	UIKRigController* Controller = RuntimeRig ? UIKRigController::GetController(RuntimeRig) : nullptr;
	if (!Controller || !Controller->SetSkeletalMesh(SkeletalMesh))
	{
		Error = TEXT("Cannot bind the runtime IK rig to its skeletal mesh.");
		return false;
	}
	TSet<FName> GoalNames;
	TArray<FVoxelAssetIKChain> OrderedChains = Data.RuntimeIKChains;
	OrderedChains.StableSort([](const FVoxelAssetIKChain& A, const FVoxelAssetIKChain& B)
	{
		return A.Solver == EVoxelRuntimeIKSolver::BoneTransform && B.Solver != EVoxelRuntimeIKSolver::BoneTransform;
	});
	for (const FVoxelAssetIKChain& Chain : OrderedChains)
	{
		const FAnimationAuthoringBone* Start = Data.Bones.FindByPredicate([&Chain](const FAnimationAuthoringBone& Bone) { return Bone.Id == Chain.StartBone; });
		const FAnimationAuthoringBone* End = Data.Bones.FindByPredicate([&Chain](const FAnimationAuthoringBone& Bone) { return Bone.Id == Chain.EndBone; });
		if (Chain.Goal.IsNone() || GoalNames.Contains(Chain.Goal) || !End ||
			(Chain.Solver != EVoxelRuntimeIKSolver::Limb && Chain.Solver != EVoxelRuntimeIKSolver::BoneTransform) ||
			(Chain.Solver == EVoxelRuntimeIKSolver::Limb && (!Start || Start == End)))
		{
			Error = TEXT("Runtime IK chains require unique goals and distinct valid start and end bones.");
			return false;
		}
		if (Chain.Solver == EVoxelRuntimeIKSolver::BoneTransform)
		{
			GoalNames.Add(Chain.Goal);
			const int32 Solver = Controller->AddSolver(TEXT("/Script/IKRig.IKRigSetTransform"));
			if (Solver == INDEX_NONE || Controller->AddNewGoal(Chain.Goal, End->Name) != Chain.Goal || !Controller->ConnectGoalToSolver(Chain.Goal, Solver))
			{
				Error = TEXT("Cannot configure runtime IK bone target: ") + Chain.Goal.ToString();
				return false;
			}
			continue;
		}
		FGuid Parent = End->Parent;
		int32 Depth = 0;
		while (Parent.IsValid() && Parent != Start->Id && Depth++ < Data.Bones.Num())
		{
			const FAnimationAuthoringBone* Bone = Data.Bones.FindByPredicate([&Parent](const FAnimationAuthoringBone& Entry) { return Entry.Id == Parent; });
			Parent = Bone ? Bone->Parent : FGuid();
		}
		if (Parent != Start->Id || Depth < 1)
		{
			Error = TEXT("Runtime limb IK requires at least three bones from start to end: ") + Chain.Goal.ToString();
			return false;
		}
		GoalNames.Add(Chain.Goal);
		const int32 Solver = Controller->AddSolver(TEXT("/Script/IKRig.IKRigLimbSolver"));
		if (Solver == INDEX_NONE || !Controller->SetStartBone(Start->Name, Solver) ||
			Controller->AddNewGoal(Chain.Goal, End->Name) != Chain.Goal || !Controller->ConnectGoalToSolver(Chain.Goal, Solver))
		{
			Error = TEXT("Cannot configure runtime IK chain: ") + Chain.Goal.ToString();
			return false;
		}
	}
	return SaveProduct(*RuntimeRig, Data.Id, TEXT("RuntimeIKRig"));
}

bool FVoxelAssetBuildJob::BuildRetargetAssets()
{
	const FScopedExternalAssetVisibility Visibility(Data.Paths.Meshes);
	if (!Step(LOCTEXT("RetargetAssets", "Build IK rig and retargeter"))) return false;
	const FString RigPath = AssetPath(Data.Paths.Animations, TEXT("IK_"), Data.Name, Data.Id);
	bool bFound = false;
	UIKRigDefinition* IKRig = Cast<UIKRigDefinition>(Reuse(*UIKRigDefinition::StaticClass(), RigPath, Data.Id, TEXT("IKRig"), bFound));
	if (bFound && !IKRig) return false;
	if (IKRig && IKRig->GetPreviewMesh() != SkeletalMesh)
	{
		Error = TEXT("The saved IK checkpoint uses a different skeletal mesh. Start a new build.");
		return false;
	}
	if (!bFound)
	{
		IKRig = Cast<UIKRigDefinition>(Create(*UIKRigDefinition::StaticClass(), RigPath));
		if (!IKRig) return false;
		if (!AssetAuthoringRetarget::ConfigureRig(*IKRig, *SkeletalMesh, Error)) return false;
		if (!SaveProduct(*IKRig, Data.Id, TEXT("IKRig"))) return false;
	}
	if (!BuildRuntimeIKRig()) return false;
	if (Data.SourceIKRig.IsNull()) return true;
	const FString RetargeterPath = AssetPath(Data.Paths.Animations, TEXT("RTG_"), Data.Name, Data.Id);
	UIKRetargeter* Retargeter = Cast<UIKRetargeter>(Reuse(*UIKRetargeter::StaticClass(), RetargeterPath, Data.Id, TEXT("Retargeter"), bFound));
	if (bFound)
	{
		if (!Retargeter || Retargeter->GetIKRig(ERetargetSourceOrTarget::Target) == IKRig) return Retargeter != nullptr;
		Error = TEXT("The saved retargeter checkpoint uses a different target rig. Start a new build.");
		return false;
	}
	Retargeter = Cast<UIKRetargeter>(Create(*UIKRetargeter::StaticClass(), RetargeterPath));
	if (!Retargeter) return false;
	if (!AssetAuthoringRetarget::ConfigureRetargeter(*Retargeter, *IKRig, Data.SourceIKRig, Error)) return false;
	return SaveProduct(*Retargeter, Data.Id, TEXT("Retargeter"));
}

bool FVoxelAssetBuildJob::BuildAnimation(const FAnimationAuthoringClip& InClip)
{
	if (!Step(FText::Format(LOCTEXT("Animation", "Sample animation: {0}"), FText::FromName(InClip.Name))))
	{
		return false;
	}
	const FString PackageName = AssetPath(Data.Paths.Animations, TEXT("A_"), InClip.Name, InClip.Id);
	bool bFound = false;
	UAnimSequence* Sequence = Cast<UAnimSequence>(Reuse(*UAnimSequence::StaticClass(), PackageName, InClip.Id, TEXT("Animation"), bFound));
	if (bFound)
	{
		if (!Sequence || Sequence->GetSkeleton() == Skeleton) return Sequence != nullptr;
		Error = TEXT("The saved animation checkpoint uses a different skeleton. Start a new build: ") + PackageName;
		return false;
	}
	bool bHasKeys = false;
	bool bHasStepSegments = false;
	bool bAllSegmentsStep = true;
	for (const FAnimationAuthoringTrack& Track : InClip.Tracks)
	{
		bHasKeys = bHasKeys || !Track.Keys.IsEmpty();
		for (int32 KeyIndex = 0; KeyIndex + 1 < Track.Keys.Num(); ++KeyIndex)
		{
			const bool bStep = Track.Keys[KeyIndex].Interpolation == EAnimationAuthoringInterpolation::Step;
			bHasStepSegments = bHasStepSegments || bStep;
			bAllSegmentsStep = bAllSegmentsStep && bStep;
		}
	}
	const bool bSolo = InClip.Layers.ContainsByPredicate([](const FAnimationAuthoringLayer& InLayer) { return InLayer.bSolo && !InLayer.bMuted; });
	for (const FAnimationAuthoringLayer& Layer : InClip.Layers)
	{
		if (Layer.bMuted || Layer.Weight <= 0.0f || (bSolo && !Layer.bSolo))
		{
			continue;
		}
		for (const FAnimationAuthoringTrack& Track : Layer.Tracks)
		{
			if (!Layer.BoneMask.IsEmpty() && !Layer.BoneMask.Contains(Track.Bone))
			{
				continue;
			}
			if (!Track.Keys.IsEmpty())
			{
				bHasKeys = true;
				// 分层合成逐帧烘焙，不能把单层 Step 优化直接套到最终混合结果。
				bAllSegmentsStep = false;
			}
			for (int32 KeyIndex = 0; KeyIndex + 1 < Track.Keys.Num(); ++KeyIndex)
			{
				bHasStepSegments = bHasStepSegments || Track.Keys[KeyIndex].Interpolation == EAnimationAuthoringInterpolation::Step;
			}
		}
	}
	if (!bHasKeys && InClip.Contacts.IsEmpty())
	{
		Error = TEXT("The clip has no authored keys or constraints: ") + InClip.Name.ToString();
		return false;
	}
	if (static_cast<int64>(InClip.NumFrames + 1) * Rig.Bones.Num() > 4000000)
	{
		Error = TEXT("Animation sampling exceeds the four-million bone-key budget.");
		return false;
	}
	struct FBoneSamples
	{
		TArray<FVector3f> Positions;
		TArray<FQuat4f> Rotations;
		TArray<FVector3f> Scales;
	};
	struct FSamplingResult
	{
		TArray<FBoneSamples> Bones;
		TArray<FString> Warnings;
		FString Error;
		bool bSucceeded = false;
	};
	TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
	const FAnimationAuthoringRig SnapshotRig = Rig;
	const FAnimationAuthoringClip SnapshotClip = InClip;
	TFuture<FSamplingResult> Future = Async(EAsyncExecution::ThreadPool, [SnapshotRig, SnapshotClip, Cancellation]()
	{
		FSamplingResult Result;
		Result.Bones.SetNum(SnapshotRig.Bones.Num());
		for (FBoneSamples& Bone : Result.Bones)
		{
			Bone.Positions.Reserve(SnapshotClip.NumFrames + 1);
			Bone.Rotations.Reserve(SnapshotClip.NumFrames + 1);
			Bone.Scales.Reserve(SnapshotClip.NumFrames + 1);
		}
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		TArray<FTransform> FirstPose;
		double MaximumContactError = 0.0;
		for (int32 Frame = 0; Frame <= SnapshotClip.NumFrames; ++Frame)
		{
			if (Cancellation->Load() || !FAnimationAuthoring::Evaluate(SnapshotRig, &SnapshotClip, Frame, Local, Component, Result.Error))
			{
				return Result;
			}
			if (Frame == 0)
			{
				FirstPose = Local;
			}
			for (int32 BoneIndex = 0; BoneIndex < Local.Num(); ++BoneIndex)
			{
				if (!FAnimationAuthoring::IsFiniteTransform(Local[BoneIndex]))
				{
					Result.Error = TEXT("Sampling produced an invalid bone transform.");
					return Result;
				}
				FBoneSamples& Samples = Result.Bones[BoneIndex];
				Samples.Positions.Add(FVector3f(Local[BoneIndex].GetTranslation()));
				Samples.Rotations.Add(FQuat4f(Local[BoneIndex].GetRotation()));
				Samples.Scales.Add(FVector3f(Local[BoneIndex].GetScale3D()));
			}
			for (const FAnimationAuthoringContact& Contact : SnapshotClip.Contacts)
			{
				if (Contact.Type == EAnimationAuthoringConstraint::Position && Contact.Weight >= 0.999f && Frame >= Contact.StartFrame && Frame <= Contact.EndFrame)
				{
					MaximumContactError = FMath::Max(MaximumContactError, FVector::Distance(Component[SnapshotRig.Indices.FindChecked(Contact.Bone)].GetTranslation(), Contact.TargetCm));
				}
			}
		}
		if (MaximumContactError > 0.5)
		{
			Result.Warnings.Add(FString::Printf(TEXT("%s has up to %.3f cm contact residual; check reach, rotation limits and competing constraints."), *SnapshotClip.Name.ToString(), MaximumContactError));
		}
		if (SnapshotClip.bLoop)
		{
			for (int32 BoneIndex = 0; BoneIndex < Local.Num(); ++BoneIndex)
			{
				if (SnapshotClip.bRootMotion && SnapshotRig.Parents[BoneIndex] == INDEX_NONE)
				{
					continue;
				}
				if (!FirstPose[BoneIndex].Equals(Local[BoneIndex], 0.001))
				{
					Result.Warnings.Add(TEXT("Loop endpoints differ in ") + SnapshotClip.Name.ToString() + TEXT("; review the loop transition."));
					break;
				}
			}
		}
		Result.bSucceeded = true;
		return Result;
	});
	while (!Future.IsReady())
	{
		Progress.EnterProgressFrame(0.0f);
		if (IsCancelled())
		{
			Cancellation->Store(true);
		}
		FPlatformProcess::Sleep(0.01f);
	}
	FSamplingResult Samples = Future.Get();
	if (Cancellation->Load() || IsCancelled())
	{
		return false;
	}
	if (!Samples.bSucceeded)
	{
		Error = MoveTemp(Samples.Error);
		return false;
	}
	for (const FString& Warning : Samples.Warnings)
	{
		Build.Warnings.AddUnique(Warning);
	}
	Sequence = Cast<UAnimSequence>(Create(*UAnimSequence::StaticClass(), PackageName));
	if (!Sequence)
	{
		return false;
	}
	Sequence->SetSkeleton(Skeleton);
	Sequence->SetPreviewMesh(SkeletalMesh, false);
	Sequence->bEnableRootMotion = InClip.bRootMotion;
	Sequence->bLoop = InClip.bLoop;
	Sequence->RateScale = 1.0f;
	Sequence->Interpolation = bHasStepSegments && bAllSegmentsStep && InClip.Contacts.IsEmpty() ? EAnimInterpolationType::Step : EAnimInterpolationType::Linear;
	if (bHasStepSegments && Sequence->Interpolation != EAnimInterpolationType::Step)
	{
		Build.Warnings.AddUnique(TEXT("Mixed step/contact clip ") + InClip.Name.ToString() + TEXT(" is sampled at its source frame rate and interpolated linearly between native samples; review subframe discontinuities."));
	}
	IAnimationDataController& Controller = Sequence->GetController();
	Controller.InitializeModel();
	Controller.OpenBracket(LOCTEXT("Populate", "Populate voxel animation"), false);
	bool bBracketOpen = true;
	ON_SCOPE_EXIT
	{
		if (bBracketOpen)
		{
			Controller.CloseBracket(false);
		}
	};
	Controller.SetFrameRate(FFrameRate(InClip.FrameRate, 1), false);
	Controller.SetNumberOfFrames(FFrameNumber(InClip.NumFrames), false);
	for (const int32 BoneIndex : Rig.Order)
	{
		const FName BoneName = Rig.Bones[BoneIndex].Name;
		const FBoneSamples& Keys = Samples.Bones[BoneIndex];
		if (!Controller.AddBoneCurve(BoneName, false) || !Controller.SetBoneTrackKeys(BoneName, Keys.Positions, Keys.Rotations, Keys.Scales, false))
		{
			Error = TEXT("Animation data controller rejected bone track: ") + BoneName.ToString();
			return false;
		}
	}
	Controller.NotifyPopulated();
	Controller.CloseBracket(false);
	bBracketOpen = false;
	if (!Sequence->GetDataModel() || Sequence->GetDataModel()->GetNumberOfFrames() != InClip.NumFrames || Sequence->GetDataModel()->GetNumberOfKeys() != InClip.NumFrames + 1)
	{
		Error = TEXT("Animation model frame/key count differs from the authored clip.");
		return false;
	}
	Sequence->InitializeNotifyTrack();
	for (const FAnimationAuthoringMarker& Marker : InClip.Markers)
	{
		FAnimNotifyEvent& Notify = Sequence->Notifies.AddDefaulted_GetRef();
		Notify.NotifyName = Marker.Name;
		Notify.TrackIndex = 0;
		Notify.Link(Sequence, static_cast<float>(Marker.Frame) / InClip.FrameRate);
	}
	Sequence->SortNotifies();
	Sequence->PostEditChange();
	if (!SaveProduct(*Sequence, InClip.Id, TEXT("Animation")))
	{
		return false;
	}
	return true;
}

bool FVoxelAssetBaker::ImportSkeleton(const USkeleton& InSkeleton, TArray<FAnimationAuthoringBone>& OutBones, FString& OutError)
{
	return FAnimationAuthoringImport::ImportSkeleton(InSkeleton, OutBones, OutError);
}

bool FVoxelAssetBaker::ImportSequence(const UAnimSequence& InSequence, const TArray<FAnimationAuthoringBone>& InBones, FAnimationAuthoringClip& OutClip, FString& OutError)
{
	return FAnimationAuthoringImport::ImportSequence(InSequence, InBones, OutClip, OutError);
}

bool FVoxelAssetBuildJob::BuildIcon(UObject& InMesh)
{
	if (!Step(LOCTEXT("Icon", "Render standalone icon")))
	{
		return false;
	}
	const int32 Size = 256;
	const FString PackageName = AssetPath(Data.Paths.Textures, TEXT("T_Icon_"), Data.Name);
	const bool bManaged = Data.Paths.IconSources.StartsWith(TEXT("/"));
	const FString RelativeFilename = (bManaged ? Data.Paths.IconSources : FString(TEXT("Assets")) / Data.Paths.IconSources) / (FPackageName::GetLongPackageAssetName(PackageName) + TEXT(".png"));
	FString Filename;
	if (bManaged)
	{
		if (!VoxelAssetIconSource::Resolve(RelativeFilename, Filename))
		{
			Error = TEXT("The icon source mount is unavailable: ") + RelativeFilename;
			return false;
		}
	}
	else
	{
		Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / RelativeFilename);
	}
	const FString HashKey = TEXT("File:") + RelativeFilename;
	const bool bHasFile = IFileManager::Get().FileExists(*Filename);
	if (bHasFile)
	{
		const FString* ExpectedHash = SavedHashes.Find(HashKey);
		const FString* ManifestHash = Build.SourceHashes.Find(RelativeFilename);
		if (!ExpectedHash || !ManifestHash || *ManifestHash != *ExpectedHash || *ExpectedHash != FVoxelAssetBaker::FileHash(Filename))
		{
			Error = TEXT("Icon source already exists without an unchanged build checkpoint: ") + Filename;
			return false;
		}
		Build.SourceFiles.AddUnique(RelativeFilename);
	}
	bool bFound = false;
	UTexture2D* Texture = Cast<UTexture2D>(Reuse(*UTexture2D::StaticClass(), PackageName, Data.Id, TEXT("Icon"), bFound));
	if (bFound)
	{
		if (!bHasFile && Texture)
		{
			Error = TEXT("The saved icon source PNG is missing. Start a new build.");
		}
		return Texture && bHasFile;
	}
	TArray<FColor> Pixels;
	if (bHasFile)
	{
		FImage Image;
		if (!FImageUtils::LoadImage(*Filename, Image) || Image.SizeX != Size || Image.SizeY != Size || Image.NumSlices != 1)
		{
			Error = TEXT("Cannot resume the standalone icon PNG.");
			return false;
		}
		Image.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::sRGB);
		Pixels.SetNumUninitialized(Size * Size);
		FMemory::Memcpy(Pixels.GetData(), Image.RawData.GetData(), Pixels.Num() * sizeof(FColor));
	}
	else
	{
		if (!FApp::CanEverRender())
		{
			Error = TEXT("Icon rendering requires an editor RHI; commandlets must enable rendering.");
			return false;
		}
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false));
		TStrongObjectPtr<UTextureCube> Environment;
		if (!AssetAuthoringPreviewScene::ConfigureIconScene(Scene, Environment, Error))
		{
			return false;
		}
		TArray<UPrimitiveComponent*> Components;
		FBox Bounds(ForceInit);
		if (USkeletalMesh* Mesh = Cast<USkeletalMesh>(&InMesh))
		{
			USkeletalMeshComponent* Component = AssetAuthoringPreviewScene::AddSkeletalIconSubject(Scene, *Mesh);
			Bounds += Component->Bounds.GetBox();
			Components.Add(Component);
		}
		else
		{
			// 每个部件只放一次，保持其源轴心变换，也包含从静态主体剔除的活动部件。
			for (const FVoxelAssetPart& Part : Data.Parts)
			{
				const FVoxelAssetProduct* Product = Build.Products.FindByPredicate([&Part](const FVoxelAssetProduct& Entry) { return Entry.Source == Part.Id && Entry.Kind == TEXT("PartMesh"); });
				if (!Product)
				{
					continue;
				}
				UStaticMesh* PartMesh = Cast<UStaticMesh>(Product->Asset.TryLoad());
				if (!PartMesh)
				{
					Error = TEXT("An icon part mesh could not be loaded.");
					return false;
				}
				UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
				Component->SetStaticMesh(PartMesh);
				Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				Scene.AddComponent(Component, FVoxelAssetMesh::PartPivotTransform(Part, PartTransforms.FindChecked(Part.Id)));
				Component->UpdateBounds();
				Bounds += Component->Bounds.GetBox();
				Components.Add(Component);
			}
		}
		if (!Bounds.IsValid || Components.IsEmpty())
		{
			Error = TEXT("No visible geometry can be framed for the icon.");
			return false;
		}
		TSet<UMaterialInterface*> CachedMaterials;
		for (const TPair<FGuid, UMaterialInterface*>& Entry : Materials)
		{
			if (CachedMaterials.Contains(Entry.Value)) continue;
			CachedMaterials.Add(Entry.Value);
			if (IsCancelled())
			{
				return false;
			}
			Entry.Value->CacheShaders(EMaterialShaderPrecompileMode::Synchronous);
			const EShaderPlatform ShaderPlatform = GetFeatureLevelShaderPlatform_Checked(Scene.GetWorld()->GetFeatureLevel());
			FMaterialResource* Resource = Entry.Value->GetMaterialResource(ShaderPlatform, EMaterialQualityLevel::Num);
			if (!Resource)
			{
				Error = TEXT("A palette material has no resource for the icon preview feature level.");
				return false;
			}
			Resource->FinishCacheShaders();
			Resource->FinishCompilation();
			if (!Resource->GetCompileErrors().IsEmpty() || !Resource->IsGameThreadShaderMapComplete())
			{
				Error = TEXT("A palette shader failed or is incomplete; the icon was not captured with a fallback material: ") + Entry.Value->GetPathName();
				if (!Resource->GetCompileErrors().IsEmpty()) Error += TEXT("; ") + FString::Join(Resource->GetCompileErrors(), TEXT("; "));
				return false;
			}
		}
		if (!AssetAuthoringPreviewScene::RenderIcon(Scene, Components, Bounds, IconFraming, Size, Pixels, Error))
		{
			return false;
		}
		if (IsCancelled() || !IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true))
		{
			if (Error.IsEmpty())
			{
				Error = TEXT("Cannot create the icon source directory.");
			}
			return false;
		}
		const FImageView Image(Pixels.GetData(), Size, Size, 1, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
		if (GUnrealEd && GUnrealEd->AutoReimportManager)
		{
			GUnrealEd->AutoReimportManager->IgnoreNewFile(Filename);
			GUnrealEd->AutoReimportManager->IgnoreFileModification(Filename);
		}
		TArray64<uint8> CompressedImage;
		if (!FImageUtils::CompressImage(CompressedImage, TEXT("png"), Image, 0) || !FVoxelEditorAssetIO::SaveBytesAtomically(CompressedImage, Filename, Error))
		{
			Error = TEXT("Cannot commit the standalone icon PNG. ") + Error;
			return false;
		}
		Build.SourceFiles.AddUnique(RelativeFilename);
		const FString Hash = FVoxelAssetBaker::FileHash(Filename);
		SavedHashes.Add(HashKey, Hash);
		Build.SourceHashes.Add(RelativeFilename, Hash);
		if (SavedHashes.FindChecked(HashKey).IsEmpty() || !WriteReceipt())
		{
			if (Error.IsEmpty())
			{
				Error = TEXT("Cannot checkpoint the icon source.");
			}
			return false;
		}
	}
	Texture = Cast<UTexture2D>(Create(*UTexture2D::StaticClass(), PackageName));
	if (!Texture)
	{
		return false;
	}
	AssetAuthoringPreviewScene::InitializeIconTexture(*Texture, Size, Pixels);
	if (!Texture->AssetImportData)
	{
		Texture->AssetImportData = NewObject<UAssetImportData>(Texture);
	}
	Texture->AssetImportData->Update(Filename);
	Texture->PostEditChange();
	return SaveProduct(*Texture, Data.Id, TEXT("Icon"));
}

bool FVoxelAssetBuildJob::Run()
{
	if (!Begin() || !BuildMaterials())
	{
		return false;
	}
	UObject* IconMesh = nullptr;
	if (Data.Bones.IsEmpty())
	{
		for (const FVoxelAssetPart& Part : Data.Parts)
		{
			if (!Step(FText::Format(LOCTEXT("Part", "Build mesh: {0}"), FText::FromName(Part.Name))))
			{
				return false;
			}
			FVoxelAssetMeshResult PartMesh;
			if (!GenerateMesh(PartMesh, Part.Id, true))
			{
				return false;
			}
			if (PartMesh.ExposedFaces == 0)
			{
				continue;
			}
			UStaticMesh* Mesh = nullptr;
			if (!BuildStaticMesh(PartMesh, Part.Id, Part.Name, TEXT("PartMesh"), Part.Id, Mesh))
			{
				return false;
			}
			IconMesh = Mesh;
		}
	}
	if (!Step(LOCTEXT("MainMesh", "Build primary mesh")))
	{
		return false;
	}
	FVoxelAssetMeshResult Mesh;
	if (!GenerateMesh(Mesh, FGuid(), !Data.Bones.IsEmpty()))
	{
		return false;
	}
	if (Data.Bones.IsEmpty())
	{
		if (Mesh.ExposedFaces > 0)
		{
			UStaticMesh* StaticMesh = nullptr;
			if (!BuildStaticMesh(Mesh, Data.Id, Data.Name, TEXT("StaticMesh"), FGuid(), StaticMesh))
			{
				return false;
			}
			IconMesh = StaticMesh;
		}
		if (Data.Parts.ContainsByPredicate([this](const FVoxelAssetPart& Part) { return Part.bSeparateMesh && IsPartVisible(Part.Id); }))
		{
			FVoxelAssetMeshResult CombinedMesh;
			if (!GenerateMesh(CombinedMesh, FGuid(), true))
			{
				return false;
			}
			UStaticMesh* Combined = nullptr;
			const FName InventoryName(*(Data.Name.ToString() + TEXT("_Inventory")));
			if (!BuildStaticMesh(CombinedMesh, Data.Id, InventoryName, TEXT("CombinedStaticMesh"), FGuid(), Combined))
			{
				return false;
			}
			IconMesh = Combined;
		}
	}
	else
	{
		const FScopedGeneratedAssetTransaction GeneratedAssetTransaction;
		if (!BuildSkeletalMesh(Mesh))
		{
			return false;
		}
		if (!BuildRetargetAssets()) return false;
		IconMesh = SkeletalMesh;
		for (const FAnimationAuthoringClip& Clip : Data.Clips)
		{
			if (Clip.bIncludeInBuild && !BuildAnimation(Clip))
			{
				return false;
			}
		}
	}
	if (!IconMesh)
	{
		Error = TEXT("The content has no visible nonempty part.");
		return false;
	}
	if (!BuildIcon(*IconMesh) || IsCancelled())
	{
		return false;
	}
	Build.bSaved = true;
	if (!WriteReceipt())
	{
		Build.bSaved = false;
		return false;
	}
	Error.Reset();
	return true;
}

FString FVoxelAssetBaker::SourceFingerprint(const UVoxelAsset& InSource)
{
	return SourceFingerprint(InSource.Data, InSource.ThumbnailFraming);
}

FString FVoxelAssetBaker::SourceFingerprint(const FVoxelAssetData& InData,
	const FVoxelAssetThumbnailFraming& InIconFraming)
{
	const bool bFoliageWind = UsesStaticFoliageWind(InData);
	FString Hash = FVoxelAssetEditing::Fingerprint(InData, false, bFoliageWind);
	Hash += AssetAuthoringRetarget::FingerprintSourceRig(InData.SourceIKRig);
	if (!InData.Bones.IsEmpty())
	{
		Hash = FMD5::HashAnsiString(*(Hash + TEXT(":SkeletalProducts-v7")));
		if (InData.RuntimeIKChains.IsEmpty())
		{
			Hash += TEXT(":RuntimeIKRig-v1");
		}
		if (!InData.LOD.Levels.IsEmpty())
		{
			Hash += TEXT(":SkeletalLOD-v1");
		}
	}
	FString FramingText;
	FVoxelAssetThumbnailFraming::StaticStruct()->ExportText(FramingText, &InIconFraming, nullptr, nullptr, PPF_None, nullptr);
	Hash += TEXT(":IconFraming=") + FramingText;
	if (bFoliageWind)
	{
		Hash += TEXT(":StaticFoliageLOD-v2:RestPoseShadow-v1");
	}
	// A builder change must invalidate saved products even when source data is unchanged.
	return FMD5::HashAnsiString(*(Hash + TEXT(":StaticVertexColor-v2")));
}

bool FVoxelAssetBaker::Build(const FVoxelAssetData& InData, const FString& InSourceHash, const FGuid& InBuildId,
	TFunctionRef<bool()> InIsCancelled, FVoxelAssetBuild& OutBuild, FString& OutError,
	const FVoxelAssetThumbnailFraming& InIconFraming)
{
	OutError.Reset();
	OutBuild = FVoxelAssetBuild();
	FVoxelAssetData Snapshot = InData;
	Snapshot.References.RemoveAll([](const FVoxelAssetReference& Reference) { return Reference.EmbeddedTexture.HasPixels(); });
	FVoxelAssetBuildJob Job(Snapshot, InSourceHash, InBuildId, InIsCancelled, OutBuild, OutError, InIconFraming);
	return Job.Run();
}

#undef LOCTEXT_NAMESPACE
