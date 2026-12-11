#pragma once

#include "CoreMinimal.h"

namespace AssetMeshMaterialImport
{
	/** Replace one embedded PBR set. An external override requires its exact path as explicit consent to remove it. */
	WHFRAMEWORKEDITOR_API bool ImportSet(UObject& Source, FGuid MaterialId, const FString& BaseColorFile,
		const FString& NormalFile, const FString& MetallicRoughnessFile, const FString& ExpectedOverride, FString& Error,
		const FString& RoughnessFile = FString(), const FString& MetallicFile = FString());
}
