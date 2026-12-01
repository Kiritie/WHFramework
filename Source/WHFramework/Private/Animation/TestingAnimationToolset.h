#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingAnimationToolset.generated.h"

UCLASS()
class UTestingAnimationToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerAnimationSnapshot(const FString& PlayerContext = TEXT(""));
};
