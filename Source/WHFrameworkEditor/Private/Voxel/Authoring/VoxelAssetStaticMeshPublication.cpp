#include "Asset/Creator/AssetCreator.h"
#include "VoxelAssetBuildMeshUpdate.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSocket.h"
#include "Engine/StaticMeshSourceData.h"
#include "Materials/Material.h"
#include "MeshDescription.h"
#include "Misc/PackageName.h"
#include "Misc/AutomationTest.h"
#include "PhysicsEngine/BodySetup.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetPublication.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace VoxelStaticMeshPublicationPrivate
{
	// The baker produces source descriptions for authored LODs and reduction settings for generated LODs.
	bool CopyMesh(UStaticMesh& Target, const UStaticMesh& Source, FString& Error, const TMap<UObject*, UObject*>* References)
	{
		if (&Target == &Source)
		{
			Error = TEXT("Static mesh copying requires separate staged and existing assets.");
			return false;
		}
		TArray<FStaticMaterial> Materials = Source.GetStaticMaterials();
		if (References)
		{
			for (FStaticMaterial& Material : Materials)
			{
				if (UObject* const* Replacement = References->Find(Material.MaterialInterface.Get()))
				{
					UMaterialInterface* Mapped = Cast<UMaterialInterface>(*Replacement);
					if (!Mapped)
					{
						Error = TEXT("A mapped static mesh material is missing or has an incompatible class.");
						return false;
					}
					Material.MaterialInterface = Mapped;
				}
			}
		}
		TArray<TOptional<FMeshDescription>> Descriptions;
		Descriptions.SetNum(Source.GetNumSourceModels());
		for (int32 Index = 0; Index < Source.GetNumSourceModels(); ++Index)
		{
			if (Source.IsMeshDescriptionValid(Index))
			{
				FMeshDescription Description;
				if (!Source.CloneMeshDescription(Index, Description))
				{
					Error = TEXT("Could not copy a static mesh source description.");
					return false;
				}
				Descriptions[Index].Emplace(MoveTemp(Description));
			}
		}
		if (Descriptions.IsEmpty() || !Descriptions[0].IsSet())
		{
			Error = TEXT("The mesh has no editable LOD 0 description.");
			return false;
		}
		UBodySetup* Body = Source.GetBodySetup() ? DuplicateObject<UBodySetup>(Source.GetBodySetup(), &Target, MakeUniqueObjectName(&Target, UBodySetup::StaticClass())) : nullptr;
		if (Source.GetBodySetup() && !Body)
		{
			Error = TEXT("Could not copy the collision body.");
			return false;
		}
		TArray<TObjectPtr<UStaticMeshSocket>> Sockets;
		for (const UStaticMeshSocket* Socket : Source.Sockets)
		{
			if (!Socket) continue;
			UStaticMeshSocket* Copy = DuplicateObject<UStaticMeshSocket>(Socket, &Target, MakeUniqueObjectName(&Target, UStaticMeshSocket::StaticClass()));
			if (!Copy)
			{
				Error = TEXT("Could not copy a static mesh socket.");
				return false;
			}
			Sockets.Add(Copy);
		}
		Target.Modify();
		// Removing the source models also clears their serialized bulk data; merely
		// clearing cached descriptions would leave old authored LODs behind.
		Target.SetNumSourceModels(0);
		Target.SetNumSourceModels(Source.GetNumSourceModels());
		Target.GetSectionInfoMap() = Source.GetSectionInfoMap();
		Target.GetOriginalSectionInfoMap() = Source.GetOriginalSectionInfoMap();
		for (int32 Index = 0; Index < Source.GetNumSourceModels(); ++Index)
		{
			const FStaticMeshSourceModel& Original = Source.GetSourceModel(Index);
			FStaticMeshSourceModel& Destination = Target.GetSourceModel(Index);
			Destination.BuildSettings = Original.BuildSettings;
			Destination.ReductionSettings = Original.ReductionSettings;
			Destination.ScreenSize = Original.ScreenSize;
			if (Descriptions[Index].IsSet())
			{
				Target.CreateMeshDescription(Index, MoveTemp(Descriptions[Index].GetValue()));
				Target.CommitMeshDescription(Index);
			}
		}
		Target.SetStaticMaterials(Materials);
		Target.SetLightMapCoordinateIndex(Source.GetLightMapCoordinateIndex());
		Target.SetLightMapResolution(Source.GetLightMapResolution());
		Target.SetAutoComputeLODScreenSize(Source.GetAutoComputeLODScreenSize());
		Target.SetBodySetup(Body);
		Target.Sockets = MoveTemp(Sockets);
		TArray<FText> Errors;
		Target.Build(true, &Errors);
		if (!Errors.IsEmpty())
		{
			Error = Errors[0].ToString();
			return false;
		}
		Target.PostEditChange();
		return true;
	}

	bool UpdateMesh(UStaticMesh& Target, const UStaticMesh& BuiltMesh, TFunctionRef<bool(UStaticMesh&, FString&)> Save, FString& OutReport, const TMap<UObject*, UObject*>* References)
	{
		TStrongObjectPtr<UStaticMesh> Backup(DuplicateObject<UStaticMesh>(&Target, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UStaticMesh::StaticClass())));
		if (!Backup.IsValid())
		{
			OutReport = TEXT("Could not back up the bound static mesh; it was not changed.");
			return false;
		}
		if (Backup->GetNumSourceModels() == 0 || !Backup->IsMeshDescriptionValid(0))
		{
			OutReport = TEXT("The bound static mesh has no editable LOD 0; its previous data cannot be restored safely.");
			return false;
		}
		FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetPublisher", "PublishStaticMesh", "Publish voxel static mesh"));
		if (!CopyMesh(Target, BuiltMesh, OutReport, References) || !Save(Target, OutReport))
		{
			const FString Failure = OutReport;
			FString RestoreError;
			if (!CopyMesh(Target, *Backup.Get(), RestoreError))
			{
				OutReport = Failure + TEXT(" Restoration also failed; do not save the target. ") + RestoreError;
			}
			else OutReport = Failure + TEXT(" The target's prior mesh data was restored in memory.");
			Transaction.Cancel();
			return false;
		}
		return true;
	}
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelStaticMeshPublicationUpdateTest, "WHFramework.VoxelAsset.Publication.StaticMeshUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelStaticMeshPublicationUpdateTest::RunTest(const FString& Parameters)
{
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("Engine cube is available"), Cube)) return false;
	TStrongObjectPtr<UStaticMesh> Built(DuplicateObject<UStaticMesh>(Cube, GetTransientPackage()));
	TStrongObjectPtr<UStaticMesh> Target(DuplicateObject<UStaticMesh>(Cube, GetTransientPackage()));
	if (!TestTrue(TEXT("Mesh fixtures are available"), Built.IsValid() && Target.IsValid())) return false;
	Built->SetLightMapResolution(128);
	Target->SetLightMapResolution(64);
	UStaticMeshSocket* Socket = NewObject<UStaticMeshSocket>(Built.Get());
	Socket->SocketName = TEXT("PublicationTestSocket");
	Built->Sockets.Add(Socket);
	FString Error;
	int32 Saves = 0;
	auto Save = [&Saves](UStaticMesh&, FString&) { ++Saves; return true; };
	if (!TestTrue(TEXT("First update succeeds"), VoxelStaticMeshPublicationPrivate::UpdateMesh(*Target.Get(), *Built.Get(), Save, Error))) return false;
	TestEqual(TEXT("Lightmap settings copied"), Target->GetLightMapResolution(), 128);
	if (TestTrue(TEXT("Material slots are retained"), !Target->GetStaticMaterials().IsEmpty() && !Built->GetStaticMaterials().IsEmpty()))
	{
		TestEqual(TEXT("Material dependency copied"), Target->GetStaticMaterials()[0].MaterialInterface.Get(), Built->GetStaticMaterials()[0].MaterialInterface.Get());
	}
	if (TestTrue(TEXT("Socket is present"), !Target->Sockets.IsEmpty() && Target->Sockets.Last() != nullptr))
	{
		TestEqual(TEXT("Socket copied"), Target->Sockets.Last()->SocketName, FName(TEXT("PublicationTestSocket")));
	}
	TestEqual(TEXT("Collision dependency copied"), Target->GetBodySetup() != nullptr, Built->GetBodySetup() != nullptr);
	TestTrue(TEXT("Repeated update succeeds"), VoxelStaticMeshPublicationPrivate::UpdateMesh(*Target.Get(), *Built.Get(), Save, Error));
	TestEqual(TEXT("Repeated update retains one copy of each socket"), Target->Sockets.Num(), Built->Sockets.Num());
	TestEqual(TEXT("Both updates invoked save"), Saves, 2);
	if (!Built->GetStaticMaterials().IsEmpty() && Built->GetStaticMaterials()[0].MaterialInterface)
	{
		TStrongObjectPtr<UMaterial> ExistingMaterial(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		TMap<UObject*, UObject*> References;
		References.Add(Built->GetStaticMaterials()[0].MaterialInterface.Get(), ExistingMaterial.Get());
		TestTrue(TEXT("A staged material maps to the existing asset"), VoxelStaticMeshPublicationPrivate::UpdateMesh(*Target.Get(), *Built.Get(), Save, Error, &References));
		TestEqual(TEXT("The target uses the mapped material"), Target->GetStaticMaterials()[0].MaterialInterface.Get(), static_cast<UMaterialInterface*>(ExistingMaterial.Get()));
		References[Built->GetStaticMaterials()[0].MaterialInterface.Get()] = Target.Get();
		TestFalse(TEXT("An incompatible material mapping is rejected"), VoxelStaticMeshPublicationPrivate::CopyMesh(*Target.Get(), *Built.Get(), Error, &References));
		TestEqual(TEXT("An invalid mapping leaves the target material untouched"), Target->GetStaticMaterials()[0].MaterialInterface.Get(), static_cast<UMaterialInterface*>(ExistingMaterial.Get()));
	}
	Built->SetLightMapResolution(256);
	auto FailSave = [](UStaticMesh&, FString& OutError) { OutError = TEXT("Injected save failure"); return false; };
	TestFalse(TEXT("A save failure fails publication"), VoxelStaticMeshPublicationPrivate::UpdateMesh(*Target.Get(), *Built.Get(), FailSave, Error));
	TestEqual(TEXT("Failed publication restores previous data"), Target->GetLightMapResolution(), 128);
	TestTrue(TEXT("Failure reports restoration"), Error.Contains(TEXT("restored")));
	return true;
}
#endif
