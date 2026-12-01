#include "Widget/TestingWidgetToolset.h"

#include "Dom/JsonObject.h"
#include "Testing/TestingPlayerContext.h"
#include "Widget/TestingWidgetInteraction.h"
#include "Widget/TestingWidgetObservation.h"

FString UTestingWidgetToolset::GetPlayerUISnapshot(const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	const TSharedRef<FJsonObject> Result = FTestingWidgetObservation::Capture(*Controller);
	FTestingPlayerContext::SetSnapshotContext(*Controller, *Result);
	return FTestingPlayerContext::Serialize(Result);
}

FString UTestingWidgetToolset::GetPlayerWidgetSnapshot(const FString& WidgetTag, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	if (WidgetTag.IsEmpty())
	{
		const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetBoolField(TEXT("success"), false);
		Result->SetStringField(TEXT("error"), TEXT("A widget tag is required."));
		return FTestingPlayerContext::Serialize(Result);
	}
	const TSharedRef<FJsonObject> Result = FTestingWidgetObservation::Capture(*Controller, WidgetTag);
	FTestingPlayerContext::SetSnapshotContext(*Controller, *Result);
	return FTestingPlayerContext::Serialize(Result);
}

FString UTestingWidgetToolset::ScrollPlayerUI(const FString& WidgetPath, float Delta, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	return Controller ? FTestingPlayerContext::Serialize(FTestingWidgetObservation::Scroll(*Controller, WidgetPath, Delta)) : FTestingPlayerContext::DescribeInvalidContext();
}

FString UTestingWidgetToolset::ScrollPlayerControlIntoView(const FString& ScrollPath, const FString& ControlPath, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	return Controller ? FTestingPlayerContext::Serialize(FTestingWidgetObservation::ScrollToControl(*Controller, ScrollPath, ControlPath)) : FTestingPlayerContext::DescribeInvalidContext();
}

FString UTestingWidgetToolset::ActivatePlayerControl(const FString& WidgetPath, bool bSetText, const FString& Value, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	return Controller ? FTestingPlayerContext::Serialize(FTestingWidgetInteraction::Activate(*Controller, WidgetPath, bSetText, Value)) :
		FTestingPlayerContext::DescribeInvalidContext();
}

FString UTestingWidgetToolset::DragPlayerControl(const FString& SourceControlPath, const FString& TargetControlPath, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	return Controller ? FTestingPlayerContext::Serialize(FTestingWidgetInteraction::Drag(*Controller, SourceControlPath, TargetControlPath)) :
		FTestingPlayerContext::DescribeInvalidContext();
}
