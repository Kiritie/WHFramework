#include "Scene/Object/SceneObjectActor.h"
#include "WHFrameworkCoreMacros.h"

#include "Components/PointLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Common/Interaction/InteractionComponent.h"
#include "Common/Interaction/InteractionOptionBase.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Net/UnrealNetwork.h"
#include "Scene/Object/SceneObjectData.h"
#include "Scene/Object/SceneObjectSaveTypes.h"

ASceneObjectActor::ASceneObjectActor()
{
	bReplicates = true;
	SetReplicateMovement(true);
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;
	PrimaryActorTick.bAllowTickOnDedicatedServer = true;
	Mesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Mesh"));
	Mesh->SetupAttachment(RootComponent);
	Light = CreateDefaultSubobject<UPointLightComponent>(TEXT("Light"));
	Light->SetupAttachment(RootComponent);
	Light->SetVisibility(false);
	Light->SetCastShadows(false);
	Interaction = CreateDefaultSubobject<UInteractionComponent>(TEXT("Interaction"));
	Interaction->SetupAttachment(RootComponent);
	Interaction->SetBoxExtent(FVector(50.f));
}

void ASceneObjectActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ASceneObjectActor, ReplicatedSceneObjectState);
	DOREPLIFETIME(ASceneObjectActor, bExternallyPersisted);
}

void ASceneObjectActor::BeginPlay()
{
	Super::BeginPlay();
	if (bSceneRegistrationFailed)
	{
		// The base class deliberately disables an actor whose identity could not
		// be registered. Rebuilding its collision here would undo that safeguard.
		return;
	}
	// Loaded level actors also need their runtime components and options rebuilt.
	ConfigureSceneObject(SceneObjectData, bSceneObjectCollision);
	// Seed the transient network snapshot from the authoritative instance.
	UpdateReplicatedSceneObjectState();
}

void ASceneObjectActor::UpdateReplicatedSceneObjectState()
{
	if (!HasAuthority() || !GetIsReplicated()) return;
	ReplicatedSceneObjectState.Data = SceneObjectData;
	ReplicatedSceneObjectState.bCollisionEnabled = bSceneObjectCollision;
	ReplicatedSceneObjectState.bActive = bObjectActive;
	ReplicatedSceneObjectState.bLightVisible = bObjectLightVisible;
	ReplicatedSceneObjectState.bVoxelGrid = bMotionVoxelGrid;
	ReplicatedSceneObjectState.MotionAlpha = VisualAlpha;
	if (GetWorld() && GetWorld()->IsGameWorld()) ForceNetUpdate();
}

void ASceneObjectActor::OnRep_SceneObjectState()
{
	bMotionVoxelGrid = ReplicatedSceneObjectState.bVoxelGrid;
	if (SceneObjectData != ReplicatedSceneObjectState.Data || bSceneObjectCollision != ReplicatedSceneObjectState.bCollisionEnabled)
	{
		ConfigureSceneObject(ReplicatedSceneObjectState.Data, ReplicatedSceneObjectState.bCollisionEnabled);
	}
	RefreshSceneObjectState(ReplicatedSceneObjectState.bActive, ReplicatedSceneObjectState.bLightVisible);
	RestoreSceneObjectMotion(ReplicatedSceneObjectState.MotionAlpha);
}

void ASceneObjectActor::OnRep_ExternalPersistence()
{
	Interaction->NotifyOptionsChanged();
}

EInteractAgentType ASceneObjectActor::GetInteractAgentType() const
{
	return EInteractAgentType::Passivity;
}

UInteractionComponent* ASceneObjectActor::GetInteractionComponent() const
{
	return Interaction;
}

void ASceneObjectActor::SetActorVisible_Implementation(bool bInVisible)
{
	Super::SetActorVisible_Implementation(bInVisible);
	Light->SetVisibility(bInVisible && GetNetMode() != NM_DedicatedServer && bObjectActive &&
		bObjectLightVisible && SceneObjectData && SceneObjectData->LightIntensity > 0.f);
}

void ASceneObjectActor::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	ConfigureSceneObject(SceneObjectData, bSceneObjectCollision);
}

void ASceneObjectActor::ApplySceneObjectPayload(TConstArrayView<uint8> InPayload)
{
}

void ASceneObjectActor::ConfigureSceneObject(USceneObjectData* InData, bool bInCollisionEnabled)
{
	const bool bRestoreMotion = bVisualInitialized && SceneObjectData && InData;
	const float PreviousVisualAlpha = VisualAlpha;
	// Running actions may hold references to the current data's instanced options.
	// End them before replacing those options so callers never retain stale actions.
	Interaction->CancelInteractions();
	Interaction->bAllowConcurrentInteractions = InData && InData->bAllowConcurrentInteractions;
	for (UStaticMeshComponent* Component : VisualMeshes)
	{
		if (Component) Component->DestroyComponent();
	}
	VisualMeshes.Reset();
	EmissiveMaterials.Reset();
	for (UInteractionOptionBase* Option : DataInteractionOptions) Interaction->Options.Remove(Option);
	DataInteractionOptions.Reset();
	SceneObjectData = InData;
	bSceneObjectCollision = bInCollisionEnabled;
	UpdateReplicatedSceneObjectState();
	bVisualInitialized = false;
	SetActorTickEnabled(false);
	Mesh->SetStaticMesh(nullptr);
	Mesh->EmptyOverrideMaterials();
	Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Light->SetVisibility(false);
	if (!InData)
	{
		Interaction->NotifyOptionsChanged();
		return;
	}
	const FBox& InteractionBounds = InData->InteractionBounds.IsValid ? InData->InteractionBounds : InData->LocalBounds;
	if (InteractionBounds.IsValid && InteractionBounds.GetExtent().GetMin() > 0.0)
	{
		Interaction->SetRelativeLocation(InteractionBounds.GetCenter());
		Interaction->SetBoxExtent(InteractionBounds.GetExtent());
	}
	else
	{
		Interaction->SetRelativeLocation(FVector::ZeroVector);
		Interaction->SetBoxExtent(FVector(50.f));
	}
	for (UInteractionOptionBase* Template : InData->InteractionOptions)
	{
		if (Template)
		{
			UInteractionOptionBase* Option = DuplicateObject<UInteractionOptionBase>(Template, Interaction);
			DataInteractionOptions.Add(Option);
			Interaction->Options.Add(Option);
		}
	}
	Interaction->NotifyOptionsChanged();

	Light->SetLightColor(InData->LightColor);
	Light->SetIntensity(InData->LightIntensity);
	Light->SetAttenuationRadius(InData->LightRadius);
	if (GetNetMode() == NM_DedicatedServer && !bInCollisionEnabled) return;

	for (const FSceneObjectVisualPart& Part : InData->VisualParts)
	{
		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(this);
		Component->SetupAttachment(RootComponent);
		Component->SetCollisionEnabled(bInCollisionEnabled ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
		Component->SetStaticMesh(Part.Mesh.LoadSynchronous());
		for (int32 MaterialIndex = 0; MaterialIndex < InData->MaterialOverrides.Num() && MaterialIndex < Component->GetNumMaterials(); ++MaterialIndex)
		{
			if (UMaterialInterface* Material = InData->MaterialOverrides[MaterialIndex].LoadSynchronous())
			{
				Component->SetMaterial(MaterialIndex, Material);
			}
		}
		Component->SetRelativeTransform(FTransform(Part.ClosedRotation, Part.ClosedOffset, Part.Scale));
		Component->RegisterComponent();
		VisualMeshes.Add(Component);
		if (InData->LightIntensity > 0.f && GetNetMode() != NM_DedicatedServer)
		{
			for (int32 MaterialIndex = 0; MaterialIndex < Component->GetNumMaterials(); ++MaterialIndex)
			{
				if (UMaterialInstanceDynamic* Material = Component->CreateDynamicMaterialInstance(MaterialIndex))
				{
					EmissiveMaterials.Add(Material);
				}
			}
		}
	}
	RefreshSceneObjectState(bObjectActive, bObjectLightVisible);
	if (bRestoreMotion) RestoreSceneObjectMotion(PreviousVisualAlpha);
}

bool ASceneObjectActor::UseExternalPersistence()
{
	if (HasAnyFlags(RF_WasLoaded))
	{
		return false;
	}
	bExternallyPersisted = true;
	return true;
}

void ASceneObjectActor::LoadData(const FParameter& InSaveData, EPhase InPhase)
{
	const FSceneObjectSaveData* Saved = InSaveData.GetPtr<FSceneObjectSaveData>();
	if (!Saved || !FMath::IsFinite(Saved->MotionAlpha) || Saved->MotionAlpha < 0.f || Saved->MotionAlpha > 1.f)
	{
		MarkLoadDataFailed();
		return;
	}
	USceneObjectData* Data = USceneObjectData::ResolveAsset(Saved->ObjectData, SceneObjectData);
	if (Saved->ObjectData != FPrimaryAssetId() && !Data)
	{
		MarkLoadDataFailed();
		return;
	}
	Super::LoadData(InSaveData, InPhase);
	if (!WasLoadDataApplied()) return;
	if (PHASEC(InPhase, EPhase::Primary))
	{
		ConfigureSceneObject(Data, Saved->bCollisionEnabled);
		RefreshSceneObjectState(Saved->bActive, Saved->bLightVisible);
		RestoreSceneObjectMotion(Saved->MotionAlpha);
	}
}

FParameter ASceneObjectActor::ToData()
{
	const FParameter ParentData = Super::ToData();
	const FSceneActorSaveData* Parent = ParentData.GetPtr<FSceneActorSaveData>();
	if (!Parent) return FParameter();
	FSceneObjectSaveData Saved;
	static_cast<FSceneActorSaveData&>(Saved) = *Parent;
	Saved.ObjectData = SceneObjectData ? SceneObjectData->GetPrimaryAssetId() : FPrimaryAssetId();
	Saved.bCollisionEnabled = bSceneObjectCollision;
	Saved.bActive = bObjectActive;
	Saved.bLightVisible = bObjectLightVisible;
	Saved.MotionAlpha = VisualAlpha;
	return FParameter(MoveTemp(Saved));
}

bool ASceneObjectActor::GetSceneObjectPartId(const UPrimitiveComponent* InComponent, FGuid& OutId) const
{
	OutId.Invalidate();
	if (InComponent == Mesh) return true;
	for (int32 Index = 0; Index < VisualMeshes.Num(); ++Index)
	{
		if (VisualMeshes[Index] == InComponent)
		{
			if (!SceneObjectData || !SceneObjectData->VisualParts.IsValidIndex(Index)) return false;
			OutId = SceneObjectData->VisualParts[Index].Id;
			return SceneObjectData->FindVisualPartById(OutId) == &SceneObjectData->VisualParts[Index];
		}
	}
	return false;
}

bool ASceneObjectActor::GetInteractionSocketTransform(FName InName, FTransform& OutTransform) const
{
	return SceneObjectData && SceneObjectData->GetInteractionSocketTransform(InName, GetActorTransform(), VisualAlpha, OutTransform);
}

void ASceneObjectActor::RefreshSceneObjectState(bool bInActive, bool bInLightVisible)
{
	const bool bActiveChanged = bObjectActive != bInActive;
	if (bActiveChanged) bMotionBlocked = false;
	bObjectActive = bInActive;
	bObjectLightVisible = bInLightVisible;
	UpdateReplicatedSceneObjectState();
	if (bActiveChanged) Interaction->NotifyOptionsChanged();
	if (!SceneObjectData) return;
	Light->SetVisibility(bVisible && GetNetMode() != NM_DedicatedServer && bInActive && bInLightVisible && SceneObjectData->LightIntensity > 0.f);
	for (UMaterialInstanceDynamic* Material : EmissiveMaterials)
		Material->SetScalarParameterValue(TEXT("EmissiveIntensity"), bInActive ? 2.f : 0.f);
	TargetVisualAlpha = bInActive ? 1.f : 0.f;
	if (!bVisualInitialized)
	{
		VisualAlpha = TargetVisualAlpha;
		bVisualInitialized = true;
		Tick(0.f);
	}
	// The authoritative part state is also used by interactions on dedicated servers.
	SetActorTickEnabled(!SceneObjectData->VisualParts.IsEmpty() && !FMath::IsNearlyEqual(VisualAlpha, TargetVisualAlpha));
}

void ASceneObjectActor::RestoreSceneObjectMotion(float InAlpha)
{
	VisualAlpha = InAlpha;
	bVisualInitialized = true;
	Tick(0.f);
	UpdateReplicatedSceneObjectState();
	SetActorTickEnabled(SceneObjectData && !SceneObjectData->VisualParts.IsEmpty() && !FMath::IsNearlyEqual(VisualAlpha, TargetVisualAlpha));
}

void ASceneObjectActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!SceneObjectData) { SetActorTickEnabled(false); return; }
	if (DeltaSeconds > 0.f && CanAdvanceMotion && !CanAdvanceMotion()) return;
	const float NextAlpha = FMath::FInterpConstantTo(VisualAlpha, TargetVisualAlpha, DeltaSeconds, 1.f / FMath::Max(0.01f, SceneObjectData->TransitionSeconds));
	bool bBlocked = false;
	if (DeltaSeconds > 0.f && HasAuthority() && bSceneObjectCollision && GetWorld()->IsGameWorld())
	{
		FCollisionObjectQueryParams Objects;
		Objects.AddObjectTypesToQuery(ECC_Pawn);
		Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
		Objects.AddObjectTypesToQuery(ECC_WorldStatic);
		FCollisionQueryParams Query(SCENE_QUERY_STAT(SceneObjectMotion), false, this);
		TArray<FSceneObjectCollisionBox> FixedBoxes;
		if (!SceneObjectData->GetCollisionBoxes(GetActorTransform(), VisualAlpha, FixedBoxes, ESceneObjectCollisionParts::Stationary)) bBlocked = true;
		const float StartAlpha = VisualAlpha;
		double MaxTravel = 0.0;
		for (const FSceneObjectVisualPart& Part : SceneObjectData->VisualParts)
		{
			const UStaticMesh* PartMesh = Part.Mesh.LoadSynchronous();
			if (!PartMesh) continue;
			const FBox Bounds = PartMesh->GetBoundingBox();
			const FVector Radius = (Bounds.GetCenter().GetAbs() + Bounds.GetExtent()) * Part.Scale.GetAbs();
			const double Rotation = Part.ClosedRotation.Quaternion().AngularDistance(Part.OpenRotation.Quaternion());
			const double Travel = FVector::Distance(Part.ClosedOffset, Part.OpenOffset) + Radius.Size() * Rotation;
			MaxTravel = FMath::Max(MaxTravel, Travel * GetActorScale3D().GetAbsMax());
		}
		const int32 Steps = FMath::Max(1, FMath::CeilToInt(FMath::Abs(NextAlpha - StartAlpha) * MaxTravel));
		for (int32 Step = 1; !bBlocked && Step <= Steps; ++Step)
		{
			const float Candidate = FMath::Lerp(StartAlpha, NextAlpha, float(Step) / float(Steps));
			if (SceneObjectData->QueryMovingParts(*GetWorld(), GetActorTransform(), Candidate, Objects, Query, bMotionVoxelGrid) != ESceneObjectPlacementOverlap::Clear)
			{
				bBlocked = true;
				break;
			}
			TArray<FSceneObjectCollisionBox> MovingBoxes;
			if (!SceneObjectData->GetCollisionBoxes(GetActorTransform(), Candidate, MovingBoxes, ESceneObjectCollisionParts::Moving))
			{
				bBlocked = true;
				break;
			}
			for (const FSceneObjectCollisionBox& Moving : MovingBoxes)
			{
				for (const FSceneObjectCollisionBox& Fixed : FixedBoxes)
				{
					if (FSceneObjectPlacement::QueryBoxes(Moving.Bounds, Moving.Transform, Fixed.Bounds, Fixed.Transform) != ESceneObjectPlacementOverlap::Clear)
					{
						bBlocked = true;
						break;
					}
				}
				if (bBlocked) break;
			}
			for (int32 First = 0; !bBlocked && First < MovingBoxes.Num(); ++First)
			{
				for (int32 Second = First + 1; Second < MovingBoxes.Num(); ++Second)
				{
					const FSceneObjectCollisionBox& FirstBox = MovingBoxes[First];
					const FSceneObjectCollisionBox& SecondBox = MovingBoxes[Second];
					if (FirstBox.PartIndex != SecondBox.PartIndex && FSceneObjectPlacement::QueryBoxes(FirstBox.Bounds, FirstBox.Transform, SecondBox.Bounds, SecondBox.Transform) != ESceneObjectPlacementOverlap::Clear)
					{
						bBlocked = true;
						break;
					}
				}
			}
			if (bBlocked) break;
			VisualAlpha = Candidate;
		}
	}
	else
	{
		VisualAlpha = NextAlpha;
	}
	for (int32 Index = 0; Index < VisualMeshes.Num() && Index < SceneObjectData->VisualParts.Num(); ++Index)
	{
		const FSceneObjectVisualPart& Part = SceneObjectData->VisualParts[Index];
		VisualMeshes[Index]->SetRelativeLocation(FMath::Lerp(Part.ClosedOffset, Part.OpenOffset, VisualAlpha));
		VisualMeshes[Index]->SetRelativeRotation(FQuat::Slerp(Part.ClosedRotation.Quaternion(), Part.OpenRotation.Quaternion(), VisualAlpha));
	}
	const bool bFinished = FMath::IsNearlyEqual(VisualAlpha, TargetVisualAlpha);
	if (DeltaSeconds > 0.f && HasAuthority() && CommitMotion && ((bBlocked && !bMotionBlocked) || bFinished) && !CommitMotion())
	{
		SetActorTickEnabled(false);
		return;
	}
	bMotionBlocked = bBlocked;
	if (bFinished) SetActorTickEnabled(false);
}

FBox ASceneObjectActor::GetSceneObjectBounds() const
{
	return SceneObjectData ? SceneObjectData->GetWorldBounds(GetActorTransform()) : FBox(ForceInit);
}
