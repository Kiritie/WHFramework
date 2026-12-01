#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingAttributeToolset.generated.h"

UCLASS()
class UTestingAttributeToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerAttributes(const FString& PlayerContext = TEXT(""));

	/** 在独立 PIE 中调整附近角色的基础属性；目标为空时使用当前玩家。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString SetCharacterAttribute(const FString& ActorPath, FName AttributeName, float Value, bool bAdd = false, const FString& PlayerContext = TEXT(""));
};
