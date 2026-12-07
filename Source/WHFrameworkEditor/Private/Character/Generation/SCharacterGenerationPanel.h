#pragma once

#include "CoreMinimal.h"
#include "AI/Generation/AIModelSettings.h"
#include "Character/Asset/CharacterAsset.h"
#include "Containers/Ticker.h"
#include "HAL/PlatformProcess.h"
#include "HttpFwd.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class IDetailsView;
class SMultiLineEditableTextBox;
class SWrapBox;
class UCharacterAsset;

class SCharacterGenerationPanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SCharacterGenerationPanel) {}
		SLATE_ARGUMENT(UCharacterAsset*, SourceAsset)
		SLATE_ARGUMENT(TFunction<bool()>, CanGenerate)
		SLATE_ARGUMENT(TFunction<bool(const FString&, const FCharacterGenerationSettings&, FString&)>, PreviewModel)
		SLATE_ARGUMENT(TFunction<bool(FString&)>, ApplyModel)
		SLATE_ARGUMENT(TFunction<void()>, DiscardModel)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SCharacterGenerationPanel() override;

private:
	using FApiResult = TFunction<void(const FJsonObject&)>;

	struct FDesignUpload
	{
		FString View;
		TArray<uint8> Body;
	};

	struct FDesignSubmission
	{
		FString Boundary;
		TArray<FDesignUpload> Uploads;
		TArray<FString> Tokens;
	};

	bool CanEditDesign() const;
	void RefreshDesignPreviews(SWrapBox& InPreviews) const;
	FReply OpenDesignGenerator(TWeakPtr<IDetailsView> InDetails, TWeakPtr<SWrapBox> InPreviews);
	FReply GenerateOrResume();
	FReply Cancel();
	FReply Apply();
	FReply Discard();
	TSharedRef<SWidget> MakeModelSettings();
	void EditModelSettings(TFunctionRef<void(FCharacterGenerationSettings&)> Edit);
	void UploadDesignView(TSharedRef<FDesignSubmission> InSubmission);
	void SubmitModel(const FString& InRoute, const TSharedRef<FJsonObject>& InBody);
	void SendApi(const FString& Route, const TSharedPtr<FJsonObject>& Body, FApiResult OnResult);
	void SendRequest(const FString& Route, const FString& ContentType, TArray<uint8> Bytes, FApiResult OnResult);
	void Poll();
	void ReceiveTask(const FJsonObject& Data);
	void Download(const FString& ModelUrl);
	void PreviewDownloadedModel(const FString& Filename);
	void StartStudioGeneration();
	bool UpdateStudioGeneration(float DeltaTime);
	void CloseStudioProcess();
	void Finish(FText InStatus);
	void StopProcessing();

	TFunction<bool()> CanGenerate;
	TFunction<bool(const FString&, const FCharacterGenerationSettings&, FString&)> PreviewModel;
	TFunction<bool(FString&)> ApplyModel;
	TFunction<void()> DiscardModel;
	TSharedPtr<SMultiLineEditableTextBox> Description;
	FHttpRequestPtr Request;
	FTSTicker::FDelegateHandle PollHandle;
	FString TaskId;
	FString PreviewFilename;
	FString StudioDirectory;
	FProcHandle StudioProcess;
	FAIModelProfile TaskProfile;
	FCharacterGenerationSettings TaskSettings;
	FText Status;
	double PollUntil = 0;
	bool bBusy = false;
	TWeakObjectPtr<UCharacterAsset> SourceAsset;
};
