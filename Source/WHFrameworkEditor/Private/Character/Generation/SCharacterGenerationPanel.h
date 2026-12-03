#pragma once

#include "CoreMinimal.h"
#include "AI/Generation/AIModelSettings.h"
#include "HttpFwd.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class SMultiLineEditableTextBox;

class SCharacterGenerationPanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SCharacterGenerationPanel) {}
		SLATE_ARGUMENT(TFunction<bool()>, CanGenerate)
		SLATE_ARGUMENT(TFunction<bool(const FString&, FString&)>, ImportModel)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SCharacterGenerationPanel() override;

private:
	using FApiResult = TFunction<void(const FJsonObject&)>;

	FReply GenerateOrResume();
	void SendApi(const FString& Route, const TSharedPtr<FJsonObject>& Body, FApiResult OnResult);
	void Poll();
	void ReceiveTask(const FJsonObject& Data);
	void Download(const FString& ModelUrl);
	void Finish(FText InStatus);

	TFunction<bool()> CanGenerate;
	TFunction<bool(const FString&, FString&)> ImportModel;
	TSharedPtr<SMultiLineEditableTextBox> Description;
	FHttpRequestPtr Request;
	FString TaskId;
	FAIModelProfile TaskProfile;
	FText Status;
	double PollUntil = 0;
	bool bBusy = false;
};
