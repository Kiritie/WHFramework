#include "Voxel/Prefabs/VoxelPrefab.h"
#include "Common/LifecycleTypes.h"
#include "WHFrameworkCoreMacros.h"
#include "Voxel/Prefabs/Data/VoxelPrefabData.h"
#include "Voxel/VoxelModule.h"
#include "Voxel/Voxels/VoxelItemBridge.h"
#include "Voxel/Components/VoxelMeshComponent.h"
#include "Voxel/Chunks/VoxelSectionSnapshot.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Geometry/VoxelSectionMesher.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"

AVoxelPrefab::AVoxelPrefab()
{
    PrimaryActorTick.bCanEverTick = false;
    if (!GetRootComponent())
    {
        SetRootComponent(CreateDefaultSubobject<USceneComponent>(TEXT("PrefabRoot")));
    }
}

bool AVoxelPrefab::SetPreviewAsset(UVoxelPrefabData* Asset, double Size, FString& Error)
{
    if (!Asset)
    {
        Error = TEXT("Prefab asset is null");
        return false;
    }
    FVoxelPrefabSaveData Cells;
    if (!Asset->DecodePlacementCells(Cells, Error) || !SetPreviewData(Cells, Size, Error))
    {
        return false;
    }
    PreviewAsset = Asset;
    return true;
}

bool AVoxelPrefab::SetPreviewData(const FVoxelPrefabSaveData& Value, double Size, FString& Error)
{
    check(IsInGameThread());
    Error.Reset();
    if (!GetWorld() || !FMath::IsFinite(Size) || Size <= 0.0 || Size > 10000.0)
    {
        Error = TEXT("Invalid prefab preview world or block size");
        return false;
    }
    UVoxelModule* Module = UVoxelModule::GetPtr(GetWorld());
    const auto Registry = Module ? Module->GetRegistry() : nullptr;
    const auto Shapes = Module ? Module->GetShapes() : nullptr;
    if (!Registry || !UVoxelPrefabData::ValidateCells(Value, *Registry, Error))
    {
        if (Error.IsEmpty()) Error = TEXT("Prefab preview registry is unavailable");
        return false;
    }
    if (Value.Cells.IsEmpty() || GetNetMode() == NM_DedicatedServer)
    {
        ClearPreview();
        PreviewData = Value;
        PreviewBlockSize = Size;
        return true;
    }
    UVoxelMaterialSet* Materials = Module->GetMaterialSet();
    if (!Shapes || !Materials || !Materials->Validate(Error))
    {
        if (Error.IsEmpty()) Error = TEXT("Prefab preview rendering resources are unavailable");
        return false;
    }
    TMap<FIntVector, FVoxelBlockState> Blocks;
    TSet<FVoxelSectionKey> UniqueKeys;
    for (const FVoxelPrefabCell& Cell : Value.Cells)
    {
        if (Cell.bClear)
        {
            continue;
        }
        FVoxelBlockState State;
        if (!FVoxelItemBridge::ToBlock(*Registry, Cell.Item, State))
        {
            Error = TEXT("Prefab block resolution failed");
            return false;
        }
        Blocks.Add(Cell.Offset, State);
        UniqueKeys.Add(VoxelCoord::Section(Cell.Offset));
    }
    auto Sample = [&Blocks](const FIntVector& Position)
    {
        const auto* Found = Blocks.Find(Position);
        return Found ? Found->Pack() : uint32(0);
    };
    TArray<FVoxelSectionKey> Keys = UniqueKeys.Array();
    Keys.Sort();
    TArray<FVoxelSectionMeshResult> Results;
    uint64 TotalBytes = 0;
    for (const FVoxelSectionKey& Key : Keys)
    {
        FVoxelSectionSnapshot Snapshot;
        Snapshot.Section = FIntVector(Key.X, Key.Y, Key.Z);
        Snapshot.Blocks.SetNumUninitialized(VoxelBlock::Volume);
        const FIntVector Origin = VoxelCoord::Origin(Key);
        for (int32 I = 0; I < VoxelBlock::Volume; ++I)
        {
            Snapshot.Blocks[I] = Sample(Origin + VoxelCoord::Unlinear(uint16(I)));
        }
        for (uint8 Face = 0; Face < 6; ++Face)
        {
            Snapshot.Known[Face] = true;
            Snapshot.Halo[Face].SetNumUninitialized(VoxelBlock::Size * VoxelBlock::Size);
            const int32 Axis = Face / 2;
            const int32 U = (Axis + 1) % 3;
            const int32 V = (Axis + 2) % 3;
            for (int32 Y = 0; Y < VoxelBlock::Size; ++Y)
            {
                for (int32 X = 0; X < VoxelBlock::Size; ++X)
                {
                    FIntVector P = FIntVector::ZeroValue;
                    P[Axis] = (Face & 1) ? -1 : VoxelBlock::Size;
                    P[U] = X;
                    P[V] = Y;
                    Snapshot.Halo[Face][X + Y * VoxelBlock::Size] = Sample(Origin + P);
                }
            }
        }
        FVoxelSectionMeshResult Result;
        if (!FVoxelSectionMesher::Build(Snapshot, *Registry, *Shapes, Result, nullptr, 1.0,
            FIntVector::ZeroValue, 0, false, nullptr, Size))
        {
            Error = TEXT("Prefab meshing failed");
            return false;
        }
        TotalBytes += Result.Bytes();
        if (TotalBytes > 64ull * 1024 * 1024)
        {
            Error = TEXT("Prefab mesh exceeds 64 MiB");
            return false;
        }
        Results.Add(MoveTemp(Result));
    }
    TArray<TObjectPtr<UMeshComponent>> Created;
    TMap<uint16, UInstancedStaticMeshComponent*> ModelComponents;
    auto Rollback = [this, &Created]()
    {
        for (UMeshComponent* Mesh : Created)
        {
            if (Mesh)
            {
                RemoveInstanceComponent(Mesh);
                Mesh->DestroyComponent();
            }
        }
        Created.Reset();
    };
    for (const FVoxelSectionMeshResult& Result : Results)
    {
        for (const auto& Placement : Result.WorldModelInstances)
        {
            const auto* Definition = Registry->Find(Placement.TypeId);
            auto*& Component = ModelComponents.FindOrAdd(Placement.TypeId);
            if (!Component)
            {
                UStaticMesh* Model = Definition ? Cast<UStaticMesh>(Definition->WorldRenderMesh.TryLoad()) : nullptr;
                if (!Model) { Error = TEXT("Missing prefab static model"); Rollback(); return false; }
                Component = NewObject<UInstancedStaticMeshComponent>(this);
                Created.Add(Component);
                AddInstanceComponent(Component);
                Component->SetupAttachment(GetRootComponent());
                Component->SetStaticMesh(Model);
                Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                Component->SetCanEverAffectNavigation(false);
                Component->SetVisibility(false, true);
                Component->RegisterComponent();
                if (!Component->IsRegistered()) { Error = TEXT("Prefab instance registration failed"); Rollback(); return false; }
            }
            const FVector Position = (FVector(Placement.OwnerCell) + FVector(0.5, 0.5, 0)) * Size + Definition->ModelOffsetCm;
            Component->AddInstance(FTransform(Position));
        }
        for (const FVoxelRenderBatch& Batch : Result.Batches)
        {
            if (Batch.Mesh.Triangles.IsEmpty()) continue;
            UMaterialInterface* Material = Materials->FindMaterial(Batch.Group, Batch.Bank, Batch.MaterialVariant);
            if (!Material)
            {
                Error = TEXT("Prefab material bank is missing");
                Rollback();
                return false;
            }
            UVoxelMeshComponent* Mesh = NewObject<UVoxelMeshComponent>(this);
            if (!Mesh)
            {
                Error = TEXT("Prefab mesh allocation failed");
                Rollback();
                return false;
            }
            Created.Add(Mesh);
            AddInstanceComponent(Mesh);
            Mesh->SetupAttachment(GetRootComponent());
            Mesh->SetVisibility(false, true);
            Mesh->SetRelativeLocation(FVector(Result.Stamp.Section * VoxelBlock::Size) * Size);
            if (!Mesh->Apply(Batch.Mesh, Size, Material))
            {
                Error = TEXT("Prefab mesh submission failed");
                Rollback();
                return false;
            }
            Mesh->RegisterComponent();
            if (!Mesh->IsRegistered())
            {
                Error = TEXT("Prefab component registration failed");
                Rollback();
                return false;
            }
        }
    }
    // Publish only after all new meshes exist. Failure above leaves the old preview intact.
    ClearPreview();
    PreviewMeshes = MoveTemp(Created);
    PreviewData = Value;
    PreviewBlockSize = Size;
    for (UMeshComponent* Mesh : PreviewMeshes) Mesh->SetVisibility(true, true);
    return true;
}

void AVoxelPrefab::ClearPreview()
{
    for (UMeshComponent* Mesh : PreviewMeshes)
    {
        if (Mesh)
        {
            RemoveInstanceComponent(Mesh);
            Mesh->DestroyComponent();
        }
    }
    PreviewMeshes.Reset();
    PreviewData.Cells.Reset();
    PreviewAsset = nullptr;
}

void AVoxelPrefab::OnDespawn_Implementation(EObjectDespawnMode Mode)
{
    ClearPreview();
    Super::OnDespawn_Implementation(Mode);
}

void AVoxelPrefab::LoadData(const FParameter& Value, EPhase Phase)
{
    if (!PHASEC(Phase, EPhase::Primary)) return;
    const FVoxelPrefabSaveData* Data = Value.GetPtr<FVoxelPrefabSaveData>();
    FString Error;
    if (!Data || !SetPreviewData(*Data, PreviewBlockSize, Error))
    {
        UE_LOG(LogTemp, Error, TEXT("Prefab preview load failed: %s"),
            Data ? *Error : TEXT("wrong parameter type"));
    }
}

FParameter AVoxelPrefab::ToData()
{
    return FParameter(PreviewData);
}

void AVoxelPrefab::EndPlay(const EEndPlayReason::Type Reason)
{
    ClearPreview();
    Super::EndPlay(Reason);
}
