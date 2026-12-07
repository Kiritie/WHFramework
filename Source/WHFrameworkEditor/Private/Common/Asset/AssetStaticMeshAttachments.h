#pragma once

#include "CoreMinimal.h"

class UBodySetup;
class UStaticMesh;

namespace AssetStaticMeshAttachments
{
	bool AddCollisionBox(UBodySetup& Body, FName Name, const FVector& ExtentCm, const FTransform& Transform, FString& Error);
	bool AddSocket(UStaticMesh& Mesh, FName Name, const FTransform& Transform, FString& Error);
}
