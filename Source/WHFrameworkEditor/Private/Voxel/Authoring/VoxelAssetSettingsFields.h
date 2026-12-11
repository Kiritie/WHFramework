#pragma once

#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "VoxelAssetSettingsFields.generated.h"

USTRUCT()
struct FVoxelAssetSettingsFields
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Build")
	FVoxelAssetLOD LOD;

	UPROPERTY(EditAnywhere, Category = "Animation", meta = (AllowedClasses = "/Script/IKRig.IKRigDefinition", DisplayName = "SourceIKRig"))
	FSoftObjectPath SourceIKRig;

	UPROPERTY(EditAnywhere, Category = "Animation")
	TMap<FName, FName> MontageSlotGroups;

	UPROPERTY(EditAnywhere, Category = "Build")
	bool bStaticFoliageWind = false;
};
