#include "Common/Visual/VisualAssetData.h"

#include "Components/DecalComponent.h"
#include "Components/AudioComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "Kismet/GameplayStatics.h"
#include "NiagaraComponent.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Particles/ParticleSystem.h"
#include "Particles/ParticleSystemComponent.h"
#include "Sound/SoundBase.h"

USceneComponent* FVisualAssetData::Attach(AActor& Owner, USceneComponent& Parent, FName Point, bool bAutoActivate) const
{
	USceneComponent* Component = nullptr;
	if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset))
	{
		UStaticMeshComponent* Visual = NewObject<UStaticMeshComponent>(&Owner);
		Visual->SetStaticMesh(Mesh);
		Component = Visual;
	}
	else if (USkeletalMesh* SkeletalMesh = Cast<USkeletalMesh>(Asset))
	{
		USkeletalMeshComponent* Visual = NewObject<USkeletalMeshComponent>(&Owner);
		Visual->SetSkeletalMesh(SkeletalMesh);
		Component = Visual;
	}
	else if (UParticleSystem* Effect = Cast<UParticleSystem>(Asset))
	{
		UParticleSystemComponent* Visual = NewObject<UParticleSystemComponent>(&Owner);
		Visual->SetTemplate(Effect);
		Component = Visual;
	}
	else if (UNiagaraSystem* NiagaraEffect = Cast<UNiagaraSystem>(Asset))
	{
		UNiagaraComponent* Visual = NewObject<UNiagaraComponent>(&Owner);
		Visual->SetAsset(NiagaraEffect);
		Component = Visual;
	}
	else if (UMaterialInterface* Material = Cast<UMaterialInterface>(Asset))
	{
		UDecalComponent* Visual = NewObject<UDecalComponent>(&Owner);
		Visual->SetDecalMaterial(Material);
		Visual->DecalSize = FVector(10.f);
		Component = Visual;
	}
	else if (USoundBase* Sound = Cast<USoundBase>(Asset))
	{
		UAudioComponent* Audio = NewObject<UAudioComponent>(&Owner);
		Audio->SetSound(Sound);
		Component = Audio;
	}
	if (!Component) return nullptr;
	Component->SetAutoActivate(bAutoActivate);
	if (UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component))
	{
		Primitive->SetCastShadow(false);
		Primitive->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Primitive->SetGenerateOverlapEvents(false);
	}
	Component->SetupAttachment(&Parent, Point);
	Component->SetRelativeTransform(RelativeTransform);
	Component->RegisterComponent();
	return Component;
}

void FVisualAssetData::Play(UWorld& World, const FTransform& Origin) const
{
	const FTransform WorldTransform = RelativeTransform * Origin;
	if (UParticleSystem* Particle = Cast<UParticleSystem>(Asset))
	{
		UGameplayStatics::SpawnEmitterAtLocation(&World, Particle, WorldTransform);
	}
	else if (UNiagaraSystem* Niagara = Cast<UNiagaraSystem>(Asset))
	{
		UNiagaraFunctionLibrary::SpawnSystemAtLocation(&World, Niagara, WorldTransform.GetLocation(), WorldTransform.Rotator(), WorldTransform.GetScale3D());
	}
	else if (USoundBase* Sound = Cast<USoundBase>(Asset))
	{
		UGameplayStatics::PlaySoundAtLocation(&World, Sound, WorldTransform.GetLocation(), WorldTransform.Rotator());
	}
}

void FVisualAttachmentData::Attach(AActor& Owner, USceneComponent& Parent, TArray<USceneComponent*>& OutComponents, bool bAutoActivate, FVector OriginOffset) const
{
	const FTransform Group(FQuat::Identity, FVector::ZeroVector, Scale);
	for (const FVisualAssetData& Asset : Assets)
	{
		FVisualAssetData Entry = Asset;
		Entry.RelativeTransform = Asset.RelativeTransform * Group;
		Entry.RelativeTransform.AddToTranslation(OriginOffset);
		if (USceneComponent* Component = Entry.Attach(Owner, Parent, Socket, bAutoActivate)) OutComponents.Add(Component);
	}
}

void FVisualAttachmentData::Play(UWorld& World, const FTransform& Origin) const
{
	const FTransform Group(FQuat::Identity, FVector::ZeroVector, Scale);
	for (const FVisualAssetData& Asset : Assets)
	{
		FVisualAssetData Entry = Asset;
		Entry.RelativeTransform = Asset.RelativeTransform * Group;
		Entry.Play(World, Origin);
	}
}
