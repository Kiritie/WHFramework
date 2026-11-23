#include "AssetRegistry/AssetRegistryModule.h"
#include "Editor.h"
#include "Engine/Texture2D.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelOwnedDeletionListTest, "WHFramework.VoxelAsset.Deletion.OwnedAssets", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDuplicateIdentityDeletionTest, "WHFramework.VoxelAsset.Deletion.DuplicateIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMovedSourceDeletionTest, "WHFramework.VoxelAsset.Deletion.CrossMountMove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMovedSourceDeletionTest::RunTest(const FString& Parameters)
{
	const FString Unique = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* SourcePackage = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test/Move_") + Unique));
	UVoxelAsset* Source = NewObject<UVoxelAsset>(SourcePackage, TEXT("Source"), RF_Public | RF_Standalone);
	Source->InitializeNewAsset();
	const FGuid OriginalId = Source->Data.Id;
	const FString OriginalDirectory = Source->Data.Paths.Meshes;
	UPackage* SameMount = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test/Rename_") + Unique));
	if (!TestTrue(TEXT("The source can be renamed within its mount"), Source->Rename(TEXT("Renamed"), SameMount, REN_DontCreateRedirectors))) return false;
	TestTrue(TEXT("Same-mount rename preserves the source GUID"), Source->Data.Id == OriginalId);
	TestEqual(TEXT("Same-mount rename retains its owned directory"), Source->Data.Paths.Meshes, OriginalDirectory);
	UPackage* Destination = CreatePackage(*(TEXT("/WHFramework/VoxelAssetPathTests/Move_") + Unique));
	if (!TestTrue(TEXT("The source can be moved to another mount"), Source->Rename(TEXT("Moved"), Destination, REN_DontCreateRedirectors))) return false;
	TestTrue(TEXT("Renaming preserves the source GUID"), Source->Data.Id == OriginalId);
	FString Error;
	TestFalse(TEXT("Cross-mount outputs require explicit migration"), FVoxelAssetEditing::ValidateManagedPaths(*Source, Error));
	FCanDeleteAssetResult Result;
	FEditorDelegates::OnAssetsCanDelete.Broadcast({Source}, Result);
	TestFalse(TEXT("Deletion is refused while the source points to a different mount"), Result.Get());
	Source->Data.Id.Invalidate();
	FCanDeleteAssetResult MissingIdResult;
	FEditorDelegates::OnAssetsCanDelete.Broadcast({Source}, MissingIdResult);
	TestFalse(TEXT("Deletion is refused when ownership has no valid GUID"), MissingIdResult.Get());
	Source->ClearFlags(RF_Public | RF_Standalone);
	return true;
}

bool FVoxelDuplicateIdentityDeletionTest::RunTest(const FString& Parameters)
{
	const FString Unique = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* FirstPackage = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test/DuplicateA_") + Unique));
	UPackage* SecondPackage = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test/DuplicateB_") + Unique));
	UVoxelAsset* First = NewObject<UVoxelAsset>(FirstPackage, *FPackageName::GetLongPackageAssetName(FirstPackage->GetName()), RF_Public | RF_Standalone);
	UVoxelAsset* Second = NewObject<UVoxelAsset>(SecondPackage, *FPackageName::GetLongPackageAssetName(SecondPackage->GetName()), RF_Public | RF_Standalone);
	First->InitializeNewAsset();
	Second->InitializeNewAsset();
	Second->Data.Id = First->Data.Id;
	FString IdentityError;
	TestFalse(TEXT("An unindexed loaded asset with the same GUID is rejected"), FVoxelAssetEditing::ValidateUniqueIdentity(*First, IdentityError));
	FAssetRegistryModule::AssetCreated(First);
	FAssetRegistryModule::AssetCreated(Second);
	TestFalse(TEXT("A shared GUID cannot be used for building"), FVoxelAssetEditing::ValidateUniqueIdentity(*First, IdentityError));
	FCanDeleteAssetResult Result;
	FEditorDelegates::OnAssetsCanDelete.Broadcast({First}, Result);
	TestFalse(TEXT("An identity shared with another source cannot be deleted as uniquely owned"), Result.Get());
	FAssetRegistryModule::AssetDeleted(First);
	FAssetRegistryModule::AssetDeleted(Second);
	First->ClearFlags(RF_Public | RF_Standalone);
	Second->ClearFlags(RF_Public | RF_Standalone);
	return true;
}

bool FVoxelOwnedDeletionListTest::RunTest(const FString& Parameters)
{
	const FString Unique = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* SourcePackage = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test/Deletion_") + Unique));
	UVoxelAsset* Source = NewObject<UVoxelAsset>(SourcePackage, TEXT("Source"), RF_Public | RF_Standalone);
	Source->InitializeNewAsset();
	const FString OwnedPath = Source->GetManagedRoot() / Source->Data.Id.ToString(EGuidFormats::Digits) / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* OwnedPackage = CreatePackage(*OwnedPath);
	UTexture2D* Owned = NewObject<UTexture2D>(OwnedPackage, *FPackageName::GetLongPackageAssetName(OwnedPath), RF_Public | RF_Standalone);
	const FString OtherPath = Source->GetManagedRoot() / FGuid::NewGuid().ToString(EGuidFormats::Digits) / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* OtherPackage = CreatePackage(*OtherPath);
	UTexture2D* Other = NewObject<UTexture2D>(OtherPackage, *FPackageName::GetLongPackageAssetName(OtherPath), RF_Public | RF_Standalone);
	FAssetRegistryModule::AssetCreated(Owned);
	FAssetRegistryModule::AssetCreated(Other);
	TSet<UObject*> Extra;
	FEditorDelegates::OnAddExtraObjectsToDelete.Broadcast({Source}, Extra);
	TestTrue(TEXT("The source's generated asset is added to the confirmation list"), Extra.Contains(Owned));
	TestFalse(TEXT("An asset belonging to another source is not added"), Extra.Contains(Other));
	FAssetRegistryModule::AssetDeleted(Owned);
	FAssetRegistryModule::AssetDeleted(Other);
	Owned->ClearFlags(RF_Public | RF_Standalone);
	Other->ClearFlags(RF_Public | RF_Standalone);
	Source->ClearFlags(RF_Public | RF_Standalone);
	return true;
}
#endif
