#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingInventoryToolset.generated.h"

UCLASS()
class UTestingInventoryToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerInventorySnapshot(const FString& PlayerContext = TEXT(""));

	/** 查询当前背包连接中玩家界面发起的请求和实际事务回执。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerInventoryOperations(const FString& AfterRequestId = TEXT("0"), const FString& PlayerContext = TEXT(""));

	/** 将当前界面中的库存槽位与控件路径对应起来。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerInventoryControls(const FString& PlayerContext = TEXT(""));
};
