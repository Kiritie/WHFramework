#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingInputToolset.generated.h"

class UInputAction;

UCLASS()
class WHFRAMEWORK_API UTestingInputToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** 查询本地玩家当前生效的 Input Action 绑定。Key 可填 W、Space 或返回的键名，留空列出全部。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerInputBindings(const FString& Key = TEXT(""), const FString& PlayerContext = TEXT(""));

	/** 持续注入动作，TimeoutSeconds > 0 且 <= 2。成功返回会话 ID，失败返回 JSON 错误。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString BeginPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds = 1.f, const FString& PlayerContext = TEXT(""));

	/** 提交持续输入，TimeoutSeconds > 0 且 <= 2，返回 JSON 接纳结果及会话 ID 或失败原因。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString StartPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds = 1.f, const FString& PlayerContext = TEXT(""));

	/** 续期现有输入会话，TimeoutSeconds > 0 且 <= 2。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static bool RenewPlayerInput(const FString& SessionId, float TimeoutSeconds = 1.f, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static bool EndPlayerInput(const FString& SessionId, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerInputStatus(const FString& SessionId, const FString& PlayerContext = TEXT(""));

private:
	static FString SubmitPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, const FString& PlayerContext, bool bReturnJsonOnSuccess);
};
