#pragma once

#include "Scene/SceneActorSaveTypes.h"
#include "UObject/PrimaryAssetId.h"
#include "SceneObjectSaveTypes.generated.h"

class USceneObjectData;

/** Instance state for a Scene Object managed by the Scene module. */
USTRUCT()
struct WHFRAMEWORK_API FSceneObjectSaveData : public FSceneActorSaveData
{
	GENERATED_BODY()

	UPROPERTY()
	FPrimaryAssetId ObjectData;

	UPROPERTY()
	bool bCollisionEnabled = true;

	UPROPERTY()
	bool bActive = false;

	UPROPERTY()
	bool bLightVisible = false;

	UPROPERTY()
	float MotionAlpha = 0.f;
};
