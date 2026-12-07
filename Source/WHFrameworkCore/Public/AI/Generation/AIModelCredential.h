#pragma once

#include "CoreMinimal.h"

namespace UE::WHFramework::AI
{
	WHFRAMEWORKCORE_API FString ResolveModelCredential(const FString& InVariableName);

#if WITH_EDITOR
	bool SaveLocalModelCredential(const FString& InVariableName, const FString& InCredential);
#endif
}
