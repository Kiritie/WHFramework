#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingTaskToolset.generated.h"

UCLASS()
class UTestingTaskToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerTaskSnapshot(const FString& PlayerContext = TEXT(""));
};
