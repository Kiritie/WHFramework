#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingInputToolset.generated.h"

class UInputAction;

UCLASS()
class UTestingInputToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString BeginPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds = 1.f, const FString& PlayerContext = TEXT(""));

	/** 提交持续输入，返回是否接纳以及会话 ID 或失败原因。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString StartPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds = 1.f, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static bool RenewPlayerInput(const FString& SessionId, float TimeoutSeconds = 1.f, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static bool EndPlayerInput(const FString& SessionId, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerInputStatus(const FString& SessionId, const FString& PlayerContext = TEXT(""));
};
