#pragma once

#include "CoreMinimal.h"

class APlayerController;
class FJsonObject;
class UUserWidget;
class UWidget;
class UWidgetTree;

/** 读取指定本地玩家当前界面；控件身份仅在当前界面存续期间有效。 */
struct WHFRAMEWORK_API FTestingWidgetObservation
{
	static TSharedRef<FJsonObject> Capture(APlayerController& Player, const FString& WidgetTag = FString());
	static TSharedRef<FJsonObject> Scroll(APlayerController& Player, const FString& WidgetPath, float Delta);
	static TSharedRef<FJsonObject> ScrollToControl(APlayerController& Player, const FString& ScrollPath, const FString& ControlPath);
	static void CollectPlayerScreens(APlayerController& Player, TArray<UUserWidget*>& Screens);
	static void CollectWidgets(UWidgetTree* Tree, TArray<UWidget*>& Widgets);
	static bool IsControlAvailable(const UWidget* Control);
};
