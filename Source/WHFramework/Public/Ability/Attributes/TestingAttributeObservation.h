#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UAttributeSetBase;

struct WHFRAMEWORK_API FTestingAttributeObservation
{
	static TSharedRef<FJsonObject> Capture(UAttributeSetBase& Attributes);
};
