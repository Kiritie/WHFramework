#pragma once

#include "CoreMinimal.h"
#include "Common/Base/WHActor.h"
#include "Common/Interaction/InteractionAgentInterface.h"
#include "SceneObjectActor.generated.h"

class USceneObjectData;
class UPointLightComponent;
class UStaticMeshComponent;
class UPrimitiveComponent;
class UMaterialInstanceDynamic;
class UInteractionOptionBase;
class UInteractionComponent;
class FSceneObjectInventoryDomainBridge;

USTRUCT()
struct WHFRAMEWORK_API FSceneObjectReplicatedState
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<USceneObjectData> Data = nullptr;

	UPROPERTY()
	bool bCollisionEnabled = true;

	UPROPERTY()
	bool bActive = false;

	UPROPERTY()
	bool bLightVisible = false;

	UPROPERTY()
	bool bVoxelGrid = false;

	UPROPERTY()
	float MotionAlpha = 0.f;
};

/** Shared scene object presentation. Spatial strategies supply the actor transform. */
UCLASS(Blueprintable)
class WHFRAMEWORK_API ASceneObjectActor : public AWHActor, public IInteractionAgentInterface
{
	GENERATED_BODY()

public:
	ASceneObjectActor();
	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void Tick(float DeltaSeconds) override;
	virtual EInteractAgentType GetInteractAgentType() const override;
	virtual UInteractionComponent* GetInteractionComponent() const override;
	virtual void SetActorVisible_Implementation(bool bInVisible) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	virtual void ConfigureSceneObject(USceneObjectData* InData, bool bInCollisionEnabled);
	virtual void ApplySceneObjectPayload(TConstArrayView<uint8> InPayload);
	void RefreshSceneObjectState(bool bInActive, bool bInLightVisible);
	void RestoreSceneObjectMotion(float InAlpha);

	bool IsExternallyPersisted() const { return bExternallyPersisted; }
	bool IsSceneObjectCollisionEnabled() const { return bSceneObjectCollision; }
	bool IsVoxelGridAnchored() const { return bMotionVoxelGrid; }
	float GetSceneObjectMotionAlpha() const { return VisualAlpha; }
	bool GetSceneObjectPartId(const UPrimitiveComponent* InComponent, FGuid& OutId) const;
	bool GetInteractionSocketTransform(FName InName, FTransform& OutTransform) const;

	UFUNCTION(BlueprintPure, Category = "Scene Object")
	USceneObjectData* GetSceneObjectData() const { return SceneObjectData; }

	UFUNCTION(BlueprintPure, Category = "Scene Object")
	bool IsSceneObjectActive() const { return bObjectActive; }

	UFUNCTION(BlueprintPure, Category = "Scene Object")
	bool IsSceneObjectLightVisible() const { return bObjectLightVisible; }

	/** The configured local footprint transformed into world coordinates. */
	UFUNCTION(BlueprintPure, Category = "Scene Object")
	virtual FBox GetSceneObjectBounds() const;

protected:
	virtual void BeginPlay() override;

	UFUNCTION()
	void OnRep_SceneObjectState();

	UFUNCTION()
	void OnRep_ExternalPersistence();

	void UpdateReplicatedSceneObjectState();

	UPROPERTY(Transient, ReplicatedUsing = OnRep_SceneObjectState)
	FSceneObjectReplicatedState ReplicatedSceneObjectState;

	virtual void LoadData(const FParameter& InSaveData, EPhase InPhase) override;
	virtual FParameter ToData() override;
	virtual void OnEnterInteract(IInteractionAgentInterface* InAgent) override {}
	virtual void OnLeaveInteract(IInteractionAgentInterface* InAgent) override {}

	UPROPERTY(EditAnywhere, Category = "Scene Object")
	TObjectPtr<USceneObjectData> SceneObjectData;

	UPROPERTY(EditAnywhere, Category = "Scene Object")
	bool bSceneObjectCollision = true;

	UPROPERTY(VisibleAnywhere, Category = "Scene Object")
	TObjectPtr<UStaticMeshComponent> Mesh;

	UPROPERTY(VisibleAnywhere, Category = "Scene Object")
	TObjectPtr<UPointLightComponent> Light;

	UPROPERTY(VisibleAnywhere, Category = "Scene Object")
	TObjectPtr<UInteractionComponent> Interaction;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UStaticMeshComponent>> VisualMeshes;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> EmissiveMaterials;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UInteractionOptionBase>> DataInteractionOptions;

	float VisualAlpha = 0.f;
	float TargetVisualAlpha = 0.f;
	bool bVisualInitialized = false;
	bool bMotionBlocked = false;
	bool bMotionVoxelGrid = false;
	TFunction<bool()> CanAdvanceMotion;
	TFunction<bool()> CommitMotion;
	UPROPERTY(ReplicatedUsing = OnRep_ExternalPersistence)
	bool bExternallyPersisted = false;

	/** Initial instance state, restored from the scene save when available. */
	UPROPERTY(EditAnywhere, Category = "Scene Object")
	bool bObjectActive = false;

	UPROPERTY(EditAnywhere, Category = "Scene Object")
	bool bObjectLightVisible = false;

private:
	/** Only the transactional owner may take responsibility for persistence. */
	bool UseExternalPersistence();
	friend class FSceneObjectInventoryDomainBridge;
};
