#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "TestingWidgetToolset.generated.h"

UCLASS()
class UTestingWidgetToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerUISnapshot(const FString& PlayerContext = TEXT(""));

	/** 按玩家及界面标签直接定位打开的界面，只读取该界面的控件树。 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"))
	static FString GetPlayerWidgetSnapshot(const FString& WidgetTag, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString ScrollPlayerUI(const FString& WidgetPath, float Delta, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString ScrollPlayerControlIntoView(const FString& ScrollPath, const FString& ControlPath, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString ActivatePlayerControl(const FString& WidgetPath, bool bSetText, const FString& Value, const FString& PlayerContext = TEXT(""));

	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Write"))
	static FString DragPlayerControl(const FString& SourceControlPath, const FString& TargetControlPath, const FString& PlayerContext = TEXT(""));
};
