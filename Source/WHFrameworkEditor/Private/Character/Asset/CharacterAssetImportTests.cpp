#include "Character/Asset/CharacterAsset.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "Character/Asset/CharacterAssetEditorService.h"
#include "Common/Animation/AssetAnimationReplace.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Engine/StaticMesh.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/Package.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetAnimationReplaceByNameTest, "WHFramework.Asset.Animation.ReplaceByName",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetAnimationReplaceByNameTest::RunTest(const FString& Parameters)
{
	FAnimationAuthoringClip Original;
	Original.Id = FGuid::NewGuid();
	Original.Name = TEXT("LimbCheck");
	Original.bIncludeInBuild = false;
	FAnimationAuthoringClip Duplicate = Original;
	Duplicate.Id = FGuid::NewGuid();
	FAnimationAuthoringClip Idle;
	Idle.Id = FGuid::NewGuid();
	Idle.Name = TEXT("Idle");
	TArray<FAnimationAuthoringClip> Existing{Original, Duplicate, Idle};
	TArray<FCharacterAnimationFile> Files{{TEXT("A/Take.fbx"), {Original.Id, Idle.Id}}, {TEXT("B/Take.fbx"), {Duplicate.Id}}};
	FCharacterAnimationFile IncomingFile{TEXT("C/Take.fbx"), {}};
	FAnimationAuthoringClip NewTake = Original;
	NewTake.Id = FGuid::NewGuid();
	NewTake.NumFrames = 100;
	NewTake.bIncludeInBuild = true;
	TArray<FAnimationAuthoringClip> Incoming{NewTake};
	TSet<FGuid> Replaced;
	FString Error;
	TestFalse(TEXT("Replacing local edits needs confirmation"), AssetAnimationReplace::Prepare(Existing, Files, INDEX_NONE,
		IncomingFile, Incoming, true, Replaced, Error));
	Replaced.Reset();
	if (!TestTrue(TEXT("A new path can replace the same clip name"), AssetAnimationReplace::Prepare(Existing, Files, INDEX_NONE,
		IncomingFile, Incoming, false, Replaced, Error)))
	{
		return false;
	}
	AssetAnimationReplace::Apply(Existing, Files, MoveTemp(IncomingFile), MoveTemp(Incoming), Replaced);
	if (!TestEqual(TEXT("The asset retains one clip per name"), Existing.Num(), 2) ||
		!TestEqual(TEXT("Only sources owning retained clips remain"), Files.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("The unchanged take keeps its file"), Files[0].Clips == TArray<FGuid>{Idle.Id});
	TestTrue(TEXT("The replacement keeps the original ID"), Files[1].Clips == TArray<FGuid>{Original.Id});
	TestEqual(TEXT("The replacement imports the new frame count"), Existing[1].NumFrames, 100);
	TestFalse(TEXT("The replacement keeps the original build exclusion"), Existing[1].bIncludeInBuild);
	FAnimationAuthoringClip Embedded = Original;
	Embedded.Name = TEXT("Take_Anim");
	NewTake.Name = TEXT("Take");
	TArray<FAnimationAuthoringClip> SameModelTake{NewTake};
	AssetAnimationReplace::PreserveEmbeddedSourceName(TEXT("A/Take.fbx"), TEXT("B/Take.fbx"), {Embedded}, SameModelTake);
	TestEqual(TEXT("A different file can use its own take name"), SameModelTake[0].Name, FName(TEXT("Take")));
	AssetAnimationReplace::PreserveEmbeddedSourceName(TEXT("A/Take.fbx"), TEXT("A/Take.fbx"), {Embedded}, SameModelTake);
	TestEqual(TEXT("Standalone import of the model takes the embedded name"), SameModelTake[0].Name, Embedded.Name);
	TestEqual(TEXT("Standalone import of the model takes the embedded ID"), SameModelTake[0].Id, Embedded.Id);
	return true;
}

namespace
{
	bool ReadCharacterFixturePNG(TArray<uint8>& PNG)
	{
		return FBase64::Decode(TEXT("iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEklEQVR4nGP4z8DAAMIM/4EAAB/uBfsL2WiLAAAAAElFTkSuQmCC"), PNG);
	}

	bool WriteCharacterGLTFFixture(const FString& Filename, const FString& Sidecar = FString(), bool bPurpleBaseColor = false)
	{
		TArray<uint8> PNG;
		const bool bReadImage = bPurpleBaseColor
			? FBase64::Decode(TEXT("iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAAAXNSR0IArs4c6QAAAARnQU1BAACxjwv8YQUAAAAJcEhZcwAADsMAAA7DAcdvqGQAAACHSURBVHhe7dChAQAACIAwT/dz7bwAYYXI7N6ZDYNNAxhsGsBg0wAGmwYw2DSAwaYBDDYNYLBpAINNAxhsGsBg0wAGmwYw2DSAwaYBDDYNYLBpAINNAxhsGsBg0wAGmwYw2DSAwaYBDDYNYLBpAINNAxhsGsBg0wAGmwYw2DSAwaYBDDYNYLB5glriwvpShr8AAAAASUVORK5CYII="), PNG)
			: ReadCharacterFixturePNG(PNG);
		if (!bReadImage)
		{
			return false;
		}
		const float Positions[] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
		const float Normals[] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
		const float UVs[] = {0.f, 0.f, 1.f, 0.f, 0.f, 1.f};
		const uint16 Indices[] = {0, 1, 2, 0};
		TArray<uint8> Binary;
		Binary.Append(reinterpret_cast<const uint8*>(Positions), sizeof(Positions));
		Binary.Append(reinterpret_cast<const uint8*>(Normals), sizeof(Normals));
		Binary.Append(reinterpret_cast<const uint8*>(UVs), sizeof(UVs));
		Binary.Append(reinterpret_cast<const uint8*>(Indices), sizeof(Indices));
		Binary.Append(PNG);
		const int32 BufferLength = Binary.Num();
		Binary.AddZeroed(Align(Binary.Num(), 4) - Binary.Num());
		const FString BufferURI = Sidecar.IsEmpty() ? FString() : TEXT("\"uri\":\"") + FPaths::GetCleanFilename(Sidecar) + TEXT("\",");
		const TCHAR* Scene = Sidecar.IsEmpty()
			? TEXT("\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],")
			: TEXT("\"scenes\":[{\"nodes\":[0,1]}],\"nodes\":[{\"mesh\":0,\"name\":\"FirstNode\"},{\"mesh\":0,\"name\":\"SecondNode\",\"translation\":[2,0,0]}],");
		const FString Json = FString::Printf(TEXT(
			"{\"asset\":{\"version\":\"2.0\"},\"scene\":0,%s"
			"\"meshes\":[{\"name\":\"CharacterFixture\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
			"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
			"{\"bufferView\":1,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
			"{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"},"
			"{\"bufferView\":3,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
			"\"buffers\":[{%s\"byteLength\":%d}],\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36,\"target\":34962},"
			"{\"buffer\":0,\"byteOffset\":36,\"byteLength\":36,\"target\":34962},{\"buffer\":0,\"byteOffset\":72,\"byteLength\":24,\"target\":34962},"
			"{\"buffer\":0,\"byteOffset\":96,\"byteLength\":6,\"target\":34963},{\"buffer\":0,\"byteOffset\":104,\"byteLength\":%d}],"
			"\"images\":[{\"name\":\"FixtureColor\",\"bufferView\":4,\"mimeType\":\"image/png\"}],\"textures\":[{\"source\":0}],"
			"\"materials\":[{\"name\":\"FixtureSurface\",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}]}"),
			Scene, *BufferURI, BufferLength, PNG.Num());
		if (!Sidecar.IsEmpty())
		{
			return FFileHelper::SaveStringToFile(Json, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM) &&
				FFileHelper::SaveArrayToFile(MakeArrayView64(Binary.GetData(), BufferLength), *Sidecar);
		}
		const FTCHARToUTF8 UTF8(*Json);
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, true);
		uint32 Magic = 0x46546C67;
		uint32 Version = 2;
		uint32 JsonLength = Align(UTF8.Length(), 4);
		uint32 BinLength = Binary.Num();
		uint32 Length = 28 + JsonLength + BinLength;
		uint32 JsonType = 0x4E4F534A;
		uint32 BinType = 0x004E4942;
		Writer << Magic << Version << Length << JsonLength << JsonType;
		Bytes.Append(reinterpret_cast<const uint8*>(UTF8.Get()), UTF8.Length());
		for (uint32 Index = UTF8.Length(); Index < JsonLength; ++Index)
		{
			Bytes.Add(' ');
		}
		Writer.Seek(Bytes.Num());
		Writer << BinLength << BinType;
		Bytes.Append(Binary);
		return FFileHelper::SaveArrayToFile(Bytes, *Filename);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterSourceDuplicateArchiveTest, "WHFramework.Asset.MeshSource.DuplicateArchive",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterSourceDuplicateArchiveTest::RunTest(const FString& Parameters)
{
	FCharacterSourceData Data;
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes, true);
	Writer.SetPortFlags(PPF_Duplicate);
	TestFalse(TEXT("Duplicate writer defers to reflected properties"), Data.Serialize(Writer));
	TestEqual(TEXT("Duplicate writer does not emit a compressed payload"), Bytes.Num(), 0);

	FMemoryReader Reader(Bytes, true);
	Reader.SetPortFlags(PPF_Duplicate);
	TestFalse(TEXT("Duplicate reader also defers to reflected properties"), Data.Serialize(Reader));
	TestFalse(TEXT("Duplicate reader does not try to consume package metadata"), Reader.IsError());
	TestEqual(TEXT("Duplicate reader leaves the property stream untouched"), Reader.Tell(), int64(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterPurpleBaseColorImportTest, "WHFramework.Character.Asset.PurpleBaseColorImport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterPurpleBaseColorImportTest::RunTest(const FString& Parameters)
{
	const FGuid Id = FGuid::NewGuid();
	const FString Filename = FPaths::ProjectSavedDir() / TEXT("Automation") / (TEXT("CharacterPurple_") + Id.ToString(EGuidFormats::Digits) + TEXT(".glb"));
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*Filename); };
	if (!TestTrue(TEXT("Write purple base color fixture"), WriteCharacterGLTFFixture(Filename, FString(), true)))
	{
		return false;
	}
	UPackage* Package = CreatePackage(*(TEXT("/Game/Developers/Temp/CA_Purple_") + Id.ToString(EGuidFormats::Digits)));
	TStrongObjectPtr<UCharacterAsset> Source(NewObject<UCharacterAsset>(Package, TEXT("CA_Purple"), RF_Transient | RF_Transactional));
	Source->Id = Id;
	ON_SCOPE_EXIT { Package->SetDirtyFlag(false); };
	FString Error;
	if (!FCharacterAssetEditorService::Import(*Source, Filename, Error))
	{
		AddError(Error);
		return false;
	}
	if (!TestTrue(TEXT("Base color texture imported"), Source->Data.Materials.Num() == 1 &&
		Source->Data.Textures.IsValidIndex(Source->Data.Materials[0].BaseColorTexture)))
	{
		return false;
	}
	const FCharacterSourceTexture& Texture = Source->Data.Textures[Source->Data.Materials[0].BaseColorTexture];
	TestTrue(TEXT("Base color remains sRGB"), Texture.bSRGB);
	TestEqual(TEXT("Base color is not treated as a normal map"), Texture.Compression.GetValue(), TC_Default);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterGLBImportTest, "WHFramework.Character.Asset.UnriggedTexturedGLB",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterGLBImportTest::RunTest(const FString& Parameters)
{
	const FGuid Id = FGuid::NewGuid();
	const FString Suffix = Id.ToString(EGuidFormats::Digits);
	const FString FixtureDirectory = FPaths::ProjectSavedDir() / TEXT("Automation");
	const FString Filename = FixtureDirectory / (TEXT("CharacterGLB_") + Suffix + TEXT(".glb"));
	IFileManager::Get().MakeDirectory(*FixtureDirectory, true);
	if (!TestTrue(TEXT("Write textured GLB fixture"), WriteCharacterGLTFFixture(Filename)))
	{
		return false;
	}
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*Filename); };
	const FString PackageName = TEXT("/Game/Developers/Temp/CA_Fixture_") + Suffix;
	const FString ImportDirectory = FPaths::ProjectContentDir() / TEXT("Developers/Temp/Character");
	TArray<FString> PackagesBefore;
	IFileManager::Get().FindFilesRecursive(PackagesBefore, *ImportDirectory, TEXT("*.uasset"), true, false, false);
	PackagesBefore.Sort();
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UCharacterAsset> Source(NewObject<UCharacterAsset>(Package, TEXT("CA_Fixture"), RF_Transient | RF_Transactional));
	Source->Id = Id;
	const FName RemovedSlot(TEXT("RemovedSurface"));
	Source->MaterialOverrides.Add(RemovedSlot, TSoftObjectPtr<UMaterialInterface>());
	ON_SCOPE_EXIT { Package->SetDirtyFlag(false); };
	FString Error;
	if (!FCharacterAssetEditorService::Import(*Source, Filename, Error))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("One triangle in editable source"), Source->Data.Faces.Num(), 1);
	TestTrue(TEXT("Import reports the removed slot and keeps its override for review"),
		Error.Contains(RemovedSlot.ToString()) && Source->MaterialOverrides.Contains(RemovedSlot));
	TestEqual(TEXT("Triangle vertices in editable source"), Source->Data.Vertices.Num(), 3);
	TestTrue(TEXT("GLB records a mesh node and its material section"), Source->Data.Parts.Num() == 2 && Source->Data.Faces.Num() == 1 &&
		Source->Data.Parts[0].Kind == ECharacterSourceMeshPartKind::Mesh && Source->Data.Parts[1].Kind == ECharacterSourceMeshPartKind::Section &&
		Source->Data.Parts[1].Parent == 0 && Source->Data.Faces[0].Part == 1);
	TestTrue(TEXT("Imported UVs preserve distinct coordinates"),
		Source->Data.Corners.Num() == 3 && Source->Data.Corners[0].UVs.Num() == 1 && Source->Data.Corners[1].UVs.Num() == 1 &&
		Source->Data.Corners[0].UVs[0] != Source->Data.Corners[1].UVs[0]);
	TestTrue(TEXT("Embedded base color texture"),
		Source->Data.Materials.Num() == 1 && Source->Data.Textures.IsValidIndex(Source->Data.Materials[0].BaseColorTexture));
	TestTrue(TEXT("Embedded texture bytes"), Source->Data.Textures.Num() == 1 && !Source->Data.Textures[0].Pixels.IsEmpty());
	TestTrue(TEXT("No authoring skeleton or skin weights synthesized"), Source->Data.Bones.IsEmpty() &&
		!Source->Data.Vertices.ContainsByPredicate([](const FCharacterSourceVertex& Vertex) { return !Vertex.Weights.IsEmpty(); }));
	TestTrue(TEXT("Import leaves the editable source clean relative to its baseline"), !FCharacterAssetEditorService::HasLocalEdits(*Source));
	TStrongObjectPtr<UStaticMesh> Mesh(FCharacterAssetEditorService::CreatePreviewStaticMesh(*Source, Error));
	if (!Mesh)
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Preview is a transient static mesh"), Mesh->GetOutermost() == GetTransientPackage() && Mesh->HasAnyFlags(RF_Transient));
	TestTrue(TEXT("Preview uses a transient material"), Mesh->GetStaticMaterials().Num() == 1 &&
		Mesh->GetStaticMaterials()[0].MaterialInterface &&
		Mesh->GetStaticMaterials()[0].MaterialInterface->GetOutermost() == GetTransientPackage());
	TestFalse(TEXT("Authoring validation requires the unmatched override to be resolved"),
		FCharacterAssetEditorService::ValidateAuthoringData(*Source, Error));
	TestTrue(TEXT("Authoring validation identifies the unmatched slot"), Error.Contains(RemovedSlot.ToString()));
	Source->MaterialOverrides.Remove(RemovedSlot);
	TestFalse(TEXT("No character source package persisted by import"), FPackageName::DoesPackageExist(PackageName));
	TestFalse(TEXT("Unrigged geometry cannot build skeletal products"), FCharacterAssetEditorService::Build(*Source, Error));
	TestFalse(TEXT("No saved native build"), Source->LastBuild.bSaved);
	TestTrue(TEXT("No native input references"), Source->Inputs.IsEmpty());
	TArray<FAssetData> NativeAssets;
	FAssetRegistryModule::GetRegistry().GetAssetsByPath(*Source->GetManagedDirectory(), NativeAssets, true);
	TestTrue(TEXT("No generated native packages registered"), NativeAssets.IsEmpty());
	TArray<FString> PackagesAfter;
	IFileManager::Get().FindFilesRecursive(PackagesAfter, *ImportDirectory, TEXT("*.uasset"), true, false, false);
	PackagesAfter.Sort();
	TestTrue(TEXT("Native import intermediates were never saved"), PackagesBefore == PackagesAfter);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterGLTFImportTest, "WHFramework.Character.Asset.UnriggedTexturedGLTF",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterGLTFImportTest::RunTest(const FString& Parameters)
{
	const FGuid Id = FGuid::NewGuid();
	const FString Suffix = Id.ToString(EGuidFormats::Digits);
	const FString FixtureDirectory = FPaths::ProjectSavedDir() / TEXT("Automation");
	const FString Model = FixtureDirectory / (TEXT("CharacterGLTF_") + Suffix + TEXT(".gltf"));
	const FString Sidecar = FPaths::ChangeExtension(Model, TEXT("bin"));
	IFileManager::Get().MakeDirectory(*FixtureDirectory, true);
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Model);
		IFileManager::Get().Delete(*Sidecar);
	};
	if (!TestTrue(TEXT("Write glTF model and binary sidecar"), WriteCharacterGLTFFixture(Model, Sidecar)))
	{
		return false;
	}
	const FString PackageName = TEXT("/Game/Developers/Temp/CA_GLTF_") + Suffix;
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UCharacterAsset> Source(NewObject<UCharacterAsset>(Package, TEXT("CA_GLTF"), RF_Transient | RF_Transactional));
	Source->Id = Id;
	ON_SCOPE_EXIT { Package->SetDirtyFlag(false); };
	FString Error;
	if (!FCharacterAssetEditorService::Import(*Source, Model, Error))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("glTF triangles from both scene nodes"), Source->Data.Faces.Num(), 2);
	TestTrue(TEXT("glTF retains genuine mesh names"), Source->Data.Parts.ContainsByPredicate([](const FCharacterSourceMeshPart& Part)
	{
		return Part.Kind == ECharacterSourceMeshPartKind::Mesh && Part.Name == TEXT("FirstNode");
	}) && Source->Data.Parts.ContainsByPredicate([](const FCharacterSourceMeshPart& Part)
	{
		return Part.Kind == ECharacterSourceMeshPartKind::Mesh && Part.Name == TEXT("SecondNode");
	}));
	if (Source->Data.Vertices.Num() == 6)
	{
		const FVector3f First = (Source->Data.Vertices[0].Position + Source->Data.Vertices[1].Position + Source->Data.Vertices[2].Position) / 3.f;
		const FVector3f Second = (Source->Data.Vertices[3].Position + Source->Data.Vertices[4].Position + Source->Data.Vertices[5].Position) / 3.f;
		const float EdgeLength = FVector3f::Dist(Source->Data.Vertices[0].Position, Source->Data.Vertices[1].Position);
		TestTrue(TEXT("glTF preserves relative mesh placement"), FVector3f::Dist(First, Second) > EdgeLength);
	}
	else
	{
		AddError(TEXT("glTF did not preserve three source vertices per scene mesh node."));
	}
	TestTrue(TEXT("glTF preserves its UV channel"), Source->Data.Corners.Num() == 6 &&
		Source->Data.Corners[0].UVs.Num() == 1 && Source->Data.Corners[1].UVs.Num() == 1 &&
		Source->Data.Corners[0].UVs[0] != Source->Data.Corners[1].UVs[0]);
	TestTrue(TEXT("glTF is unrigged"), Source->Data.Bones.IsEmpty());
	TestTrue(TEXT("glTF reads source pixels and binds the material"), Source->Data.Materials.Num() == 1 && Source->Data.Textures.Num() == 1 &&
		Source->Data.Materials[0].BaseColorTexture == 0 && !Source->Data.Textures[0].Pixels.IsEmpty());
	TStrongObjectPtr<UStaticMesh> Mesh(FCharacterAssetEditorService::CreatePreviewStaticMesh(*Source, Error));
	TestTrue(TEXT("glTF yields a transient preview"), Mesh.IsValid() && Mesh->GetOutermost() == GetTransientPackage());
	FCharacterSourceMeshPart* FirstPart = Source->Data.Parts.FindByPredicate([](const FCharacterSourceMeshPart& Part)
	{
		return Part.Kind == ECharacterSourceMeshPartKind::Mesh && Part.Name == TEXT("FirstNode");
	});
	if (TestNotNull(TEXT("The first part is available for visibility changes"), FirstPart))
	{
		const FString Fingerprint = FCharacterAssetEditorService::Fingerprint(*Source);
		FirstPart->bVisible = false;
		FirstPart->bLocked = true;
		TestEqual(TEXT("Outliner visibility and lock do not invalidate native build products"),
			FCharacterAssetEditorService::Fingerprint(*Source), Fingerprint);
		TStrongObjectPtr<UStaticMesh> Filtered(FCharacterAssetEditorService::CreatePreviewStaticMesh(*Source, Error, true));
		TestTrue(TEXT("Preview hides a part without hiding a second part that uses the same material"),
			Filtered.IsValid() && Filtered->GetNumTriangles(0) == 1);
		TestEqual(TEXT("Visibility preserves both source triangles"), Source->Data.Faces.Num(), 2);
	}
	TestFalse(TEXT("glTF import created no saved source or native build"), FPackageName::DoesPackageExist(PackageName) || Source->LastBuild.bSaved);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterOBJImportTest, "WHFramework.Character.Asset.UnriggedTexturedOBJ",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterOBJImportTest::RunTest(const FString& Parameters)
{
	const FGuid Id = FGuid::NewGuid();
	const FString Suffix = Id.ToString(EGuidFormats::Digits);
	const FString FixtureDirectory = FPaths::ProjectSavedDir() / TEXT("Automation");
	const FString Model = FixtureDirectory / (TEXT("CharacterOBJ_") + Suffix + TEXT(".obj"));
	const FString Materials = FPaths::ChangeExtension(Model, TEXT("mtl"));
	const FString Image = FPaths::ChangeExtension(Model, TEXT("png"));
	IFileManager::Get().MakeDirectory(*FixtureDirectory, true);
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Model);
		IFileManager::Get().Delete(*Materials);
		IFileManager::Get().Delete(*Image);
	};
	const FString ModelFile = FString::Printf(TEXT(
		"mtllib %s\no CharacterFixture\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
		"vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\n"
		"usemtl FirstSurface\nf 1/1/1 2/2/1 3/3/1\nusemtl SecondSurface\nf 1/1/1 3/3/1 4/4/1\n"),
		*FPaths::GetCleanFilename(Materials));
	const FString ImageName = FPaths::GetCleanFilename(Image);
	const FString MaterialFile = FString::Printf(TEXT(
		"newmtl FirstSurface\nillum 2\nKd 1 1 1\nmap_Kd %s\n"
		"newmtl SecondSurface\nillum 2\nKd 1 1 1\nmap_Kd %s\n"), *ImageName, *ImageName);
	TArray<uint8> PNG;
	if (!TestTrue(TEXT("Write OBJ, MTL and shared PNG"),
		ReadCharacterFixturePNG(PNG) && FFileHelper::SaveArrayToFile(PNG, *Image) &&
		FFileHelper::SaveStringToFile(ModelFile, *Model) && FFileHelper::SaveStringToFile(MaterialFile, *Materials)))
	{
		return false;
	}
	const FString PackageName = TEXT("/Game/Developers/Temp/CA_OBJ_") + Suffix;
	UPackage* Package = CreatePackage(*PackageName);
	TStrongObjectPtr<UCharacterAsset> Source(NewObject<UCharacterAsset>(Package, TEXT("CA_OBJ"), RF_Transient | RF_Transactional));
	Source->Id = Id;
	ON_SCOPE_EXIT { Package->SetDirtyFlag(false); };
	FString Error;
	if (!FCharacterAssetEditorService::Import(*Source, Model, Error))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("OBJ triangles"), Source->Data.Faces.Num(), 2);
	TestTrue(TEXT("OBJ is unrigged"), Source->Data.Bones.IsEmpty());
	TestTrue(TEXT("OBJ keeps both material slots and embeds their shared image once"), Source->Data.Materials.Num() == 2 &&
		Source->Data.Textures.Num() == 1 && Source->Data.Materials[0].BaseColorTexture == 0 &&
		Source->Data.Materials[1].BaseColorTexture == 0 && !Source->Data.Textures[0].Pixels.IsEmpty());
	TStrongObjectPtr<UStaticMesh> Mesh(FCharacterAssetEditorService::CreatePreviewStaticMesh(*Source, Error));
	TestTrue(TEXT("OBJ yields a transient preview with both surface slots"),
		Mesh.IsValid() && Mesh->GetOutermost() == GetTransientPackage() && Mesh->GetStaticMaterials().Num() == 2);
	TestFalse(TEXT("OBJ import created no saved source or native build"), FPackageName::DoesPackageExist(PackageName) || Source->LastBuild.bSaved);
	return true;
}

#endif
