#pragma once

#include "CoreMinimal.h"

class APlayerController;
class FJsonObject;
class UWidget;

/** 派发当前玩家界面的控件事件。 */
struct WHFRAMEWORK_API FTestingWidgetInteraction
{
	static TSharedRef<FJsonObject> Activate(APlayerController& Player, const FString& WidgetPath, bool bSetText, const FString& Value);
	static TSharedRef<FJsonObject> Drag(APlayerController& Player, const FString& SourceControlPath, const FString& TargetControlPath);

private:
	static UWidget* FindControl(APlayerController& Player, const FString& Path);
};
