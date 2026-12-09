#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingContextToolset.generated.h"

UCLASS()
class UTestingContextToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString ListPlayerContexts();

	/** 查询与球体相交的碰撞对象。Center 和 Radius 使用世界厘米，可选择以当前玩家为球心。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetObjectsInSphere(FVector Center, float Radius, bool bUsePlayerCenter = false, const FString& PlayerContext = TEXT(""));

	/** 开始记录当前玩家为指定目标执行的游玩过程。切换世界或受控角色后，通过 ListPlayerContexts 重新选取玩家，再开启新记录。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString BeginPlayerTestingSession(const FString& Goal, const FString& PlayerContext = TEXT(""));

	/** 记录一次观察、操作、结果或错误；DetailsJson 必须是 JSON 对象。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString AppendPlayerTestingEvidence(const FString& SessionId, const FString& Kind, const FString& Operation, const FString& DetailsJson, const FString& PlayerContext = TEXT(""));

	/** 在需要核对画面时保存当前视口的玩家区域，并关联到该次记录。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString CapturePlayerTestingFrame(const FString& SessionId, const FString& Reason, bool bIncludeSlateOverlay = false, const FString& PlayerContext = TEXT(""));

	/** 记录游玩目标的最终结果并结束会话。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString EndPlayerTestingSession(const FString& SessionId, const FString& Outcome, const FString& PlayerContext = TEXT(""));
};
