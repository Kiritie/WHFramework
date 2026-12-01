#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingAbilityActionToolset.generated.h"

UCLASS()
class UTestingAbilityActionToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** 查询玩家已观察到的能力激活编号及其业务结果。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerAbilityActionResult(const FString& ActivationId, const FString& PlayerContext = TEXT(""));
};
