#pragma once

#include "Components/MeshComponent.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "VoxelTerrainPrimitiveComponent.generated.h"

struct FVoxelTerrainRendererState;
struct FVoxelPresentedSurfaceProbe;

UCLASS(Transient)
class WHFRAMEWORK_API UVoxelTerrainPrimitiveComponent :
	public UMeshComponent
{
	GENERATED_BODY()

public:
	explicit UVoxelTerrainPrimitiveComponent(
		const FObjectInitializer& InObjectInitializer);
	virtual ~UVoxelTerrainPrimitiveComponent() override;
	virtual int32 GetNumMaterials() const override;
	virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
	virtual FBoxSphereBounds CalcBounds(
		const FTransform& InLocalToWorld) const override;
	void InitializeTerrain(
		TSharedPtr<FVoxelTerrainRendererState, ESPMode::ThreadSafe> InState);
	int32 RetainMaterial(UMaterialInterface* InMaterial, EVoxelTerrainResourceAdmission* OutAdmission = nullptr);
	UVoxelTerrainPrimitiveComponent* DetachMaterialKeeper();
	const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& GetNativeMaterialLease() const { return MaterialLease; }

	TSharedPtr<FVoxelTerrainRendererState, ESPMode::ThreadSafe> TerrainState;

#if WITH_EDITOR
	/** Sample the actual pre-material triangles of the acknowledged terrain draw snapshot, in world centimetres. */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Diagnostics")
	FString BeginPresentedSurfaceProbe(FVector Center, FVector HalfExtent);

	/** Returns pending, complete with triangle candidates, or an explicit failure for this request. */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Diagnostics")
	FString ReadPresentedSurfaceProbe(const FString& RequestId);
#endif

private:
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MaterialLease;
#if WITH_EDITOR
	TSharedPtr<FVoxelPresentedSurfaceProbe, ESPMode::ThreadSafe> SurfaceProbe;
#endif
};
