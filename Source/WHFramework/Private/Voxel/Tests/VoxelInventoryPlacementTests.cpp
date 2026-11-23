#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Ability/Inventory/InventoryItemTypes.h"
#include "Ability/Inventory/InventoryItemAssetCatalog.h"
#include "Voxel/Voxels/Data/VoxelData.h"
#include "Scene/Object/Voxel/VoxelSceneObjectData.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Runtime/VoxelRegistry.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelInventoryExternalDropTest,
    "WHFramework.Voxel.Inventory.ExternalDropIdentity",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelInventoryExternalDropTest::RunTest(const FString& Parameters)
{
    UVoxelData* Block = NewObject<UVoxelData>();
    Block->BlockName = TEXT("test:external_drop");
    Block->DropCount = 1;
    Block->DropAssetID = FPrimaryAssetId(FPrimaryAssetType(TEXT("Object")), TEXT("DA_TestObject"));
    FVoxelRegistry Registry;
    FString Error;
    TestTrue(TEXT("An object item can be a voxel drop"), Registry.Build({Block}, false, Error));
    Block->DropAssetID = FPrimaryAssetId(FPrimaryAssetType(TEXT("Voxel")), TEXT("DA_MissingBlock"));
    TestFalse(TEXT("A voxel drop must still be registered"), Registry.Build({Block}, false, Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelInventoryPlacementDeclarationTest,
    "WHFramework.Voxel.Inventory.ExplicitPlacementDeclaration",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelInventoryPlacementDeclarationTest::RunTest(const FString& Parameters)
{
    UVoxelData* Block = NewObject<UVoxelData>();
    Block->BlockName = TEXT("test:ordinary_block");
    const FInventoryItemDefinition Undeclared = Block->BuildInventoryDefinition();
    TestFalse(TEXT("A registered block is not implicitly placeable"), Undeclared.PlaceableVoxelId.IsValid());

    Block->UsePolicy = EInventoryUsePolicy::PlaceVoxel;
    UInventoryItemAssetCatalog* Catalog = NewObject<UInventoryItemAssetCatalog>();
    TArray<UAbilityItemDataBase*> Assets{Block};
    TArray<FInventoryItemDefinition> Definitions;
    FString Error;
    if (!TestTrue(TEXT("A declared block passes the actual item catalog"), Catalog->Initialize(Assets, Definitions, Error)))
    {
        AddError(Error);
        return false;
    }
    if (!TestEqual(TEXT("The catalog contains the declared item"), Definitions.Num(), 1)) return false;
    TestEqual(TEXT("The placement target is the same voxel asset"), Definitions[0].PlaceableVoxelId, Block->GetPrimaryAssetId());

    FInventoryItemRegistry Validator;
    Block->bRegisterBlock = false;
    TestFalse(TEXT("Unregistered blocks cannot declare placement"), Validator.ValidateDefinition(Block->BuildInventoryDefinition(), Error));
    Block->bRegisterBlock = true;
    Block->BlockName = TEXT("core:air");
    TestFalse(TEXT("Air cannot declare placement"), Validator.ValidateDefinition(Block->BuildInventoryDefinition(), Error));
    Block->BlockName = NAME_None;
    TestFalse(TEXT("A block without a stable name cannot declare placement"), Validator.ValidateDefinition(Block->BuildInventoryDefinition(), Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelInventorySceneFootprintTest,
    "WHFramework.Voxel.Inventory.SceneFootprint",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelInventorySceneFootprintTest::RunTest(const FString& Parameters)
{
    UVoxelSceneObjectData* Object = NewObject<UVoxelSceneObjectData>();
    Object->Footprint.AddDefaulted();
    Object->Footprint.AddDefaulted_GetRef().Offset = FIntVector(1, 0, 0);
    FVoxelSceneObjectRegistry Registry;
    FString Error;
    TestTrue(TEXT("A scene object registers its grid footprint directly"), Registry.Build({Object}, Error));
    Object->Footprint[1].Offset = FIntVector::ZeroValue;
    TestFalse(TEXT("Overlapping footprint entries are rejected"), Registry.Build({Object}, Error));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSceneObjectCollisionSupportTest,
    "WHFramework.Voxel.SceneObject.CollisionSupport",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSceneObjectCollisionSupportTest::RunTest(const FString& Parameters)
{
    (void)Parameters;
    FVoxelRegistrySnapshot Blocks;
    Blocks.Definitions.SetNum(2);
    Blocks.Definitions[1].TypeId = 1;
    Blocks.Definitions[1].bSolid = true;
    Blocks.Definitions[1].Shape = EVoxelShapeKind::Fluid;
    FVoxelShapeRegistry Shapes;
    Shapes.BuildDefaults();
    FVoxelSceneObjectDataRuntime Object;
    Object.SupportMode = EVoxelSceneObjectSupportMode::AnyFloor;
    Object.Parts.AddDefaulted();
    bool bReady = false;
    const auto ReadFluid = [](const FIntVector&, FVoxelBlockState& OutState)
    {
        OutState = FVoxelBlockState{1, 0};
        return true;
    };
    TestFalse(TEXT("A selection-only full cube does not support an object"),
        FVoxelSceneObjectRegistry::HasSupport(Object, FIntVector::ZeroValue, 0, Blocks, Shapes, ReadFluid, bReady));
    TestTrue(TEXT("The support cell was read"), bReady);
    Blocks.Definitions[1].Shape = EVoxelShapeKind::FullCube;
    TestTrue(TEXT("A solid collision cube supports an object"),
        FVoxelSceneObjectRegistry::HasSupport(Object, FIntVector::ZeroValue, 0, Blocks, Shapes, ReadFluid, bReady));
    Object.SupportMode = EVoxelSceneObjectSupportMode::BackWall;
    TestTrue(TEXT("A full cube supports a wall attachment"),
        FVoxelSceneObjectRegistry::HasSupport(Object, FIntVector::ZeroValue, 0, Blocks, Shapes, ReadFluid, bReady));
    Object.SupportMode = EVoxelSceneObjectSupportMode::Ceiling;
    TestTrue(TEXT("A full cube supports a ceiling attachment"),
        FVoxelSceneObjectRegistry::HasSupport(Object, FIntVector::ZeroValue, 0, Blocks, Shapes, ReadFluid, bReady));
    Blocks.Definitions[1].Shape = EVoxelShapeKind::Slab;
    Object.SupportMode = EVoxelSceneObjectSupportMode::AnyFloor;
    TestFalse(TEXT("A lower slab cannot support the next cell's floor"),
        FVoxelSceneObjectRegistry::HasSupport(Object, FIntVector::ZeroValue, 0, Blocks, Shapes, ReadFluid, bReady));
    TArray<FBox> Split = {FBox(FVector(0, 0, 0), FVector(0.5, 1, 1)), FBox(FVector(0.5, 0, 0), FVector(1, 1, 1))};
    TestTrue(TEXT("Adjacent collision boxes jointly cover a top face"), FVoxelShapeRegistry::HasFullCollisionTop(Split));
    Split[1].Min.X = 0.6;
    TestFalse(TEXT("A gap in collision boxes does not cover the top face"), FVoxelShapeRegistry::HasFullCollisionTop(Split));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSceneObjectIdentityTest,
    "WHFramework.Voxel.SceneObject.Identity",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSceneObjectIdentityTest::RunTest(const FString& Parameters)
{
    UVoxelSceneObjectData* Placement = NewObject<UVoxelSceneObjectData>();
    Placement->Footprint.AddDefaulted();
    Placement->UseAction = TEXT("Toggle");
    FVoxelSceneObjectRegistry Registry;
    FString Error;
    const TArray<UVoxelSceneObjectData*> Definitions{Placement};
    if (!TestTrue(TEXT("Register the scene object with its grid placement"), Registry.Build(Definitions, Error)))
    {
        AddError(Error);
        return false;
    }
    const FVoxelSceneObjectDataRuntime* Runtime = Registry.Find(Placement->GetPrimaryAssetId());
    if (!TestNotNull(TEXT("Find the registered scene object"), Runtime)) return false;
    TestTrue(TEXT("Gameplay and placement use the same definition"), Runtime->Source.Get() == Placement);
    TestTrue(TEXT("Primary asset lookup returns the registered definition"), Registry.Find(Placement->GetPrimaryAssetId()) == Runtime);
    TestTrue(TEXT("Runtime identity is the definition asset ID"), Runtime->Id == Placement->GetPrimaryAssetId());
    TestEqual(TEXT("Object action comes from the same definition"), Runtime->UseAction, Placement->UseAction);
    UObject* FirstOuter = NewObject<UObject>();
    UObject* SecondOuter = NewObject<UObject>();
    UVoxelSceneObjectData* FirstPlacement = NewObject<UVoxelSceneObjectData>(FirstOuter, TEXT("DuplicateObject"));
    UVoxelSceneObjectData* SecondPlacement = NewObject<UVoxelSceneObjectData>(SecondOuter, TEXT("DuplicateObject"));
    FirstPlacement->Footprint.AddDefaulted();
    SecondPlacement->Footprint.AddDefaulted();
    const TArray<UVoxelSceneObjectData*> DuplicateDefinitions{FirstPlacement, SecondPlacement};
    TestFalse(TEXT("Different scene objects cannot share a primary asset identity"), Registry.Build(DuplicateDefinitions, Error));
    TestTrue(TEXT("A duplicate asset identity is reported"), Error.Contains(TEXT("duplicate scene object asset identity")));
    TestTrue(TEXT("A failed rebuild preserves the previous registry"), Registry.Find(Placement->GetPrimaryAssetId()) == Runtime);
    return true;
}

#endif
