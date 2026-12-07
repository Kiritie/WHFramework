#include "Ability/Inventory/InventoryPickupActor.h"
#include "Common/InteractionTypes.h"
#include "Ability/Inventory/InventorySnapshotTypes.h"

#include "Ability/Inventory/InventoryItemAssetCatalog.h"
#include "Ability/Inventory/InventoryModule.h"
#include "Ability/Inventory/Widget/WidgetInventoryPickupIcon.h"
#include "Ability/Item/AbilityItemDataBase.h"
#include "Ability/Interaction/AbilityInteractionOptions.h"
#include "Common/Interaction/InteractionComponent.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Engine/StaticMesh.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "Net/UnrealNetwork.h"
#include "TimerManager.h"
#include "Voxel/Components/VoxelMeshComponent.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#include "Voxel/VoxelModule.h"
#include "Voxel/Voxels/Data/VoxelData.h"
#include "Voxel/Voxels/VoxelItemBridge.h"

namespace
{
    constexpr double PickupBobAmplitude = 3.0;
    constexpr double PickupHeight = 15.0;
    constexpr double PickupIconSize = 48.0;

    UMeshComponent* CreatePickupMaterialCard(AActor& Owner, UMaterialInterface& Material)
    {
        constexpr double Half = PickupIconSize * 0.5;
        constexpr double Base = PickupBobAmplitude + 2.0;
        const TArray<FVector> Quad = {{0, -Half, Base}, {0, Half, Base}, {0, Half, Base + PickupIconSize}, {0, -Half, Base + PickupIconSize}};
        TArray<FVector> Vertices = Quad;
        Vertices.Append(Quad);
        auto* Mesh = NewObject<UProceduralMeshComponent>(&Owner);
        Mesh->CreateMeshSection_LinearColor(0, Vertices, {0, 1, 2, 0, 2, 3, 4, 6, 5, 4, 7, 6},
            {FVector::ForwardVector, FVector::ForwardVector, FVector::ForwardVector, FVector::ForwardVector,
            -FVector::ForwardVector, -FVector::ForwardVector, -FVector::ForwardVector, -FVector::ForwardVector},
            {{0, 1}, {1, 1}, {1, 0}, {0, 0}, {1, 1}, {0, 1}, {0, 0}, {1, 0}}, {}, {}, false);
        Mesh->SetMaterial(0, &Material);
        Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Mesh->SetCanEverAffectNavigation(false);
        return Mesh;
    }

    UMeshComponent* CreateVoxelPickupMesh(AActor& Owner, const UVoxelData& VoxelData)
    {
        const UVoxelModule* Terrain = UVoxelModule::GetPtr(Owner.GetWorld());
        const auto Registry = Terrain ? Terrain->GetRegistry() : nullptr;
        FVoxelBlockState State;
        if (!Registry || !FVoxelItemBridge::ToBlock(*Registry, FVoxelItem(VoxelData.GetPrimaryAssetId()), State))
        {
            return nullptr;
        }

        const double WorldCellSize = Terrain->BlockSize();
        constexpr double PickupScale = 0.48;
        const double HoverHeight = WorldCellSize * 0.65;
        UStaticMesh* StaticMesh = VoxelData.PickupMesh.LoadSynchronous();
        if (!StaticMesh && VoxelData.Shape == EVoxelShapeKind::Custom)
        {
            StaticMesh = VoxelData.WorldRenderMesh.LoadSynchronous();
        }
        if (StaticMesh)
        {
            const FBox Bounds = StaticMesh->GetBoundingBox();
            const double Extent = Bounds.GetSize().GetMax();
            if (Extent <= UE_SMALL_NUMBER) return nullptr;
            const double Scale = WorldCellSize * PickupScale / Extent;
            auto* Component = NewObject<UStaticMeshComponent>(&Owner);
            Component->SetStaticMesh(StaticMesh);
            Component->SetRelativeScale3D(FVector(Scale));
            Component->SetRelativeLocation(FVector(0.0, 0.0, HoverHeight) - Bounds.GetCenter() * Scale);
            Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Component->SetCanEverAffectNavigation(false);
            return Component;
        }

        const auto Shapes = Terrain->GetShapes();
        const UVoxelMaterialSet* Materials = Terrain->GetMaterialSet();
        if (!Shapes || !Materials) return nullptr;
        FVoxelSectionSnapshot Snapshot;
        Snapshot.GridSide = 1;
        Snapshot.Blocks.Add(State.Pack());
        for (int32 Face = 0; Face < 6; ++Face)
        {
            Snapshot.Known[Face] = true;
            Snapshot.Halo[Face].Add(0);
        }
        FVoxelSectionMeshResult Result;
        if (!FVoxelSectionMesher::Build(Snapshot, *Registry, *Shapes, Result) || Result.Batches.IsEmpty())
        {
            return nullptr;
        }

        auto* Mesh = NewObject<UVoxelMeshComponent>(&Owner);
        const double Size = WorldCellSize * PickupScale;
        int32 SectionIndex = 0;
        for (const FVoxelRenderBatch& Batch : Result.Batches)
        {
            UMaterialInterface* Material = Materials->FindMaterial(Batch.Group, Batch.Bank, Batch.MaterialVariant);
            if (!Mesh->Apply(Batch.Mesh, Size, Material, SectionIndex++))
            {
                Mesh->DestroyComponent();
                return nullptr;
            }
        }
        Mesh->SetRelativeLocation(FVector(-Size * 0.5, -Size * 0.5, HoverHeight - Size * 0.5));
        return Mesh;
    }
}

AInventoryPickupActor::AInventoryPickupActor()
{
    bReplicates = true;
    SetReplicateMovement(true);
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.bStartWithTickEnabled = false;
    PrimaryActorTick.bAllowTickOnDedicatedServer = false;
    Collision = CreateDefaultSubobject<USphereComponent>(TEXT("PickupCollision"));
    Collision->SetSphereRadius(24.f);
    Collision->SetCollisionProfileName(PickupCollisionProfile);
    Collision->SetGenerateOverlapEvents(true);
    SetRootComponent(Collision);
    Interaction = CreateDefaultSubobject<UInteractionComponent>(TEXT("Interaction"));
    Interaction->SetupAttachment(Collision);
    Interaction->SetGenerateOverlapEvents(false);
    Interaction->SetBoxExtent(FVector(120.f));
    Interaction->Options.Add(CreateDefaultSubobject<UInteractionOption_AbilityPickUp>(TEXT("PickupOption")));
    VisualRoot = CreateDefaultSubobject<USceneComponent>(TEXT("PickupVisualRoot"));
    VisualRoot->SetupAttachment(Collision);
    IconPresentation = CreateDefaultSubobject<UWidgetComponent>(TEXT("PickupIconWidget"));
    IconPresentation->SetupAttachment(VisualRoot);
    IconPresentation->SetWidgetSpace(EWidgetSpace::World);
    IconPresentation->SetTwoSided(true);
    IconPresentation->SetWidgetClass(UWidgetInventoryPickupIcon::StaticClass());
    IconPresentation->SetDrawSize(FVector2D(PickupIconSize));
    IconPresentation->SetRelativeLocation(FVector(0.0, 0.0, PickupIconSize * 0.5 + PickupBobAmplitude + 2.0));
    IconPresentation->SetCollisionEnabled(ECollisionEnabled::NoCollision);
}

void AInventoryPickupActor::BeginPlay()
{
    Super::BeginPlay();
    OnRep_Presentation();
}

void AInventoryPickupActor::Tick(float InDeltaSeconds)
{
    Super::Tick(InDeltaSeconds);
    if (bCheckGroundClearance)
    {
        bCheckGroundClearance = false;
        if (const UVoxelModule* Terrain = UVoxelModule::GetPtr(GetWorld()))
        {
            const double CellSize = Terrain->BlockSize();
            const FVector Anchor = GetActorLocation();
            const FVector Down = -FVector::UpVector;
            FVoxelTraceResult Floor = Terrain->TraceCollision(Anchor, Down, CellSize * 5.0);
            if (Floor.bStartedInside)
            {
                Floor = Terrain->TraceCollision(Anchor - Down * CellSize * 1.5, Down, CellSize * 6.5);
            }
            if (Floor.Status == EVoxelTraceStatus::Hit && !Floor.bStartedInside)
            {
                const FBoxSphereBounds& Bounds = MeshPresentation ? MeshPresentation->Bounds : IconPresentation->Bounds;
                double Bottom = Bounds.Origin.Z - Bounds.BoxExtent.Z;
                if (auto* Procedural = Cast<UProceduralMeshComponent>(MeshPresentation))
                {
                    FBox Geometry(ForceInit);
                    for (int32 Index = 0; Index < Procedural->GetNumSections(); ++Index)
                    {
                        if (const FProcMeshSection* Section = Procedural->GetProcMeshSection(Index))
                        {
                            Geometry += Section->SectionLocalBox;
                        }
                    }
                    if (Geometry.IsValid) Bottom = Geometry.TransformBy(Procedural->GetComponentTransform()).Min.Z;
                }
                PresentationRestTransform.AddToTranslation(FVector(0.0, 0.0, Floor.Point.Z + PickupHeight - Bottom));
            }
        }
    }
    const double Elapsed = GetWorld()->GetTimeSeconds() - VoxelMotionStartSeconds;
    constexpr double BobPeriod = 3.8;
    constexpr double TurnPeriod = 5.0;
    const double Lift = FMath::Sin(2.0 * UE_DOUBLE_PI * FMath::Fmod(Elapsed, BobPeriod) / BobPeriod);
    const double Yaw = 2.0 * UE_DOUBLE_PI * FMath::Fmod(Elapsed, TurnPeriod) / TurnPeriod;
    FTransform Pose = PresentationRestTransform;
    Pose.AddToTranslation(FVector(0.0, 0.0, Lift * PickupBobAmplitude));
    Pose.SetRotation(FQuat(FVector::UpVector, Yaw) * Pose.GetRotation());
    VisualRoot->SetRelativeTransform(Pose);
}

void AInventoryPickupActor::EndPlay(const EEndPlayReason::Type InReason)
{
    for (IInteractionAgentInterface* Agent : GetOverlappingAgents())
    {
        if (ACharacter* Character = Cast<ACharacter>(Agent))
        {
            Character->OnCharacterMovementUpdated.RemoveDynamic(this, &ThisClass::OnNearbyCharacterMoved);
        }
    }
    CharactersInReach.Reset();
    if (System.IsValid())
    {
        System->OnCommitted.Remove(CommitHandle);
        System->OnDeleted.Remove(DeleteHandle);
    }
    if (GetWorld()) GetWorld()->GetTimerManager().ClearTimer(PresentationRetry);
    System.Reset();
    Super::EndPlay(InReason);
}

void AInventoryPickupActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(AInventoryPickupActor, bPublished);
    DOREPLIFETIME(AInventoryPickupActor, InventoryId);
    DOREPLIFETIME(AInventoryPickupActor, PickupAction);
    DOREPLIFETIME(AInventoryPickupActor, PickupCollisionProfile);
    DOREPLIFETIME(AInventoryPickupActor, PublicItemId);
    DOREPLIFETIME(AInventoryPickupActor, PublicCount);
}

bool AInventoryPickupActor::BindInventory(UInventoryModule& InSystem, const FGuid& InInventoryId)
{
    if (!HasAuthority() || InSystem.GetWorld() != GetWorld() || !InInventoryId.IsValid()) return false;
    if (System.IsValid())
    {
        System->OnCommitted.Remove(CommitHandle);
        System->OnDeleted.Remove(DeleteHandle);
    }
    CommitHandle.Reset();
    DeleteHandle.Reset();
    System = &InSystem;
    InventoryId = InInventoryId;
    if (!RefreshFromSnapshot())
    {
        System.Reset();
        InventoryId.Invalidate();
        return false;
    }
    CommitHandle = InSystem.OnCommitted.AddUObject(this, &ThisClass::HandleCommit);
    DeleteHandle = InSystem.OnDeleted.AddUObject(this, &ThisClass::HandleDeleted);
    return true;
}

void AInventoryPickupActor::InitializePresentation(const FGuid& InInventoryId, const FPrimaryAssetId& InItemId, int32 InCount)
{
    if (!HasAuthority()) return;
    InventoryId = InInventoryId;
    PublicItemId = InItemId;
    PublicCount = FMath::Max(0, InCount);
    OnRep_Presentation();
    ForceNetUpdate();
}

FGuid AInventoryPickupActor::GetInventoryId() const { return InventoryId; }
int32 AInventoryPickupActor::GetPublicCount() const { return PublicCount; }
FPrimaryAssetId AInventoryPickupActor::GetPublicItemId() const { return PublicItemId; }
FName AInventoryPickupActor::GetPickupAction() const { return PickupAction; }
UInteractionComponent* AInventoryPickupActor::GetInteractionComponent() const { return Interaction; }
EInteractAgentType AInventoryPickupActor::GetInteractAgentType() const { return EInteractAgentType::Passivity; }

void AInventoryPickupActor::HandleCommit(const FInventoryChangeSet& InChanges)
{
    if (InChanges.Revisions.ContainsByPredicate([this](const FInventoryRevision& Revision) { return Revision.InventoryId == InventoryId; }))
        RefreshFromSnapshot();
}

void AInventoryPickupActor::HandleDeleted(const FGuid& InInventoryId)
{
    if (InInventoryId != InventoryId) return;
    PublicCount = 0;
    OnRep_Presentation();
    ForceNetUpdate();
}

bool AInventoryPickupActor::RefreshFromSnapshot()
{
    FInventorySnapshot Snapshot;
    FString Error;
    if (!System.IsValid() || !System->GetSnapshot(InventoryId, Snapshot, Error) || Snapshot.Slots.Num() != 1) return false;
    InitializePresentation(InventoryId, Snapshot.Slots[0].Item.ItemId, Snapshot.Slots[0].Item.Count);
    return true;
}

void AInventoryPickupActor::OnRep_Presentation()
{
    const bool bAvailable = bPublished && PublicCount > 0 && PublicItemId.IsValid() && InventoryId.IsValid();
    Collision->SetCollisionProfileName(PickupCollisionProfile);
    SetActorHiddenInGame(!bAvailable);
    SetActorEnableCollision(bAvailable);
    if (!bAvailable) SetActorTickEnabled(false);
    Interaction->SetInteractable(bAvailable && !PickupAction.IsNone());
    Interaction->NotifyOptionsChanged();
    RefreshVisual();
}

void AInventoryPickupActor::RefreshVisual()
{
    if (!GetWorld() || GetWorld()->GetNetMode() == NM_DedicatedServer || PublicCount <= 0) return;
    const UInventoryModule* WorldSystem = UInventoryModule::GetPtr(GetWorld());
    const UInventoryItemAssetCatalog* Assets = WorldSystem ? WorldSystem->GetItemAssets() : nullptr;
    if (!Assets || !Assets->IsInitialized())
    {
        // 循环等待不在回调中重置自身；达到期限后给出资产启动错误。
        if (PresentationDeadline == 0.0)
        {
            PresentationDeadline = FPlatformTime::Seconds() + 60.0;
            GetWorld()->GetTimerManager().SetTimer(PresentationRetry, this, &ThisClass::RefreshVisual, 0.1f, true);
        }
        if (FPlatformTime::Seconds() >= PresentationDeadline)
        {
            GetWorld()->GetTimerManager().ClearTimer(PresentationRetry);
            UE_LOG(LogTemp, Error, TEXT("拾取表现等待物品目录超时: %s"), *GetPathName());
        }
        return;
    }
    GetWorld()->GetTimerManager().ClearTimer(PresentationRetry);
    const UAbilityItemDataBase* Definition = Assets->Find(PublicItemId);
    if (!Definition)
    {
        UE_LOG(LogTemp, Error, TEXT("拾取投影引用未注册物品: %s"), *PublicItemId.ToString());
        return;
    }
    const FInventoryMeshData& Visual = Definition->MeshData;
    const UVoxelData* VoxelData = Cast<UVoxelData>(Definition);
    if (PresentationItemId != PublicItemId)
    {
        PresentationRestTransform = Visual.LocalTransform;
        VisualRoot->SetRelativeTransform(PresentationRestTransform);
        if (MeshPresentation) MeshPresentation->DestroyComponent();
        const bool bHasVoxelMesh = VoxelData && (!VoxelData->PickupMesh.IsNull() || VoxelData->Shape == EVoxelShapeKind::Custom);
        MeshPresentation = bHasVoxelMesh ? CreateVoxelPickupMesh(*this, *VoxelData) : nullptr;
        if (!MeshPresentation) MeshPresentation = Visual.CreateComponent(this);
        if (!MeshPresentation && VoxelData && !bHasVoxelMesh)
        {
            MeshPresentation = CreateVoxelPickupMesh(*this, *VoxelData);
        }
        if (!MeshPresentation)
        {
            if (UMaterialInterface* Material = Cast<UMaterialInterface>(Definition->Icon);
                Material && Material->GetMaterial() && Material->GetMaterial()->MaterialDomain == MD_Surface)
            {
                MeshPresentation = CreatePickupMaterialCard(*this, *Material);
            }
        }
        if (MeshPresentation)
        {
            MeshPresentation->SetCastShadow(bCastPresentationShadow);
            MeshPresentation->SetupAttachment(VisualRoot);
            MeshPresentation->RegisterComponent();
        }
        bCheckGroundClearance = true;
        VoxelMotionStartSeconds = GetWorld()->GetTimeSeconds();
        PresentationItemId = PublicItemId;
    }
    SetActorTickEnabled(bPublished && PublicCount > 0);
    IconPresentation->SetVisibility(!MeshPresentation);
    if (!MeshPresentation)
    {
        IconPresentation->InitWidget();
        if (UWidgetInventoryPickupIcon* Widget = Cast<UWidgetInventoryPickupIcon>(IconPresentation->GetUserWidgetObject()))
        {
            Widget->SetItemPresentation(Definition->Icon, Definition->Name, PublicCount);
        }
    }
    OnPickupPresentationChanged(PublicItemId, PublicCount);
}

bool AInventoryPickupActor::IsInteractable(IInteractionAgentInterface* InAgent)
{
    return bPublished && PublicCount > 0 && !PickupAction.IsNone() && IInteractionAgentInterface::IsInteractable(InAgent);
}

bool AInventoryPickupActor::IsWithinPickupReach(const AActor& InInteractor) const
{
    if (PickupReach <= 0.0f) return true;

    FVector Offset = GetActorLocation() - InInteractor.GetActorLocation();
    Offset.Z = FMath::Max(0.0, FMath::Abs(Offset.Z) - InInteractor.GetSimpleCollisionHalfHeight());
    return Offset.SizeSquared() <= FMath::Square(PickupReach);
}

void AInventoryPickupActor::OnEnterInteractionRange(IInteractionAgentInterface* InAgent)
{
    ACharacter* Character = PickupReach > 0.0f && GetNetMode() != NM_DedicatedServer ? Cast<ACharacter>(InAgent) : nullptr;
    if (!Character) return;

    Character->OnCharacterMovementUpdated.AddUniqueDynamic(this, &ThisClass::OnNearbyCharacterMoved);
    if (IsWithinPickupReach(*Character)) CharactersInReach.Add(Character);
}

void AInventoryPickupActor::OnLeaveInteractionRange(IInteractionAgentInterface* InAgent)
{
    if (ACharacter* Character = Cast<ACharacter>(InAgent))
    {
        Character->OnCharacterMovementUpdated.RemoveDynamic(this, &ThisClass::OnNearbyCharacterMoved);
        CharactersInReach.Remove(Character);
    }
}

void AInventoryPickupActor::OnNearbyCharacterMoved(float InDeltaSeconds, FVector InOldLocation, FVector InOldVelocity)
{
    bool bChanged = false;
    for (IInteractionAgentInterface* Agent : GetOverlappingAgents())
    {
        ACharacter* Character = Cast<ACharacter>(Agent);
        if (!Character) continue;

        const bool bInReach = IsWithinPickupReach(*Character);
        if (bInReach == CharactersInReach.Contains(Character)) continue;
        if (bInReach) CharactersInReach.Add(Character);
        else CharactersInReach.Remove(Character);
        bChanged = true;
    }
    if (bChanged) Interaction->NotifyOptionsChanged();
}

void AInventoryPickupActor::SetHighlighted(bool bInHighlighted)
{
    if (MeshPresentation) MeshPresentation->SetRenderCustomDepth(bInHighlighted);
    IconPresentation->SetTintColorAndOpacity(bInHighlighted ? FLinearColor(0.7f, 0.9f, 1.f) : FLinearColor::White);
}

void AInventoryPickupActor::OnEnterInteract(IInteractionAgentInterface* InAgent) { SetHighlighted(true); }
void AInventoryPickupActor::OnLeaveInteract(IInteractionAgentInterface* InAgent) { SetHighlighted(false); }

void AInventoryPickupActor::SetPickupAction(FName InAction)
{
    if (!HasAuthority()) return;
    PickupAction = InAction;
    OnRep_Presentation();
    ForceNetUpdate();
}

void AInventoryPickupActor::SetPickupCollisionProfile(FName InProfile)
{
    if (!HasAuthority() || InProfile.IsNone()) return;
    PickupCollisionProfile = InProfile;
    OnRep_Presentation();
    ForceNetUpdate();
}


void AInventoryPickupActor::SetPickupPublished(bool bInPublished)
{
    if (!HasAuthority()) return;
    bPublished = bInPublished;
    OnRep_Presentation();
    ForceNetUpdate();
}
