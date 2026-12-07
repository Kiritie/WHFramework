#pragma once

#include "CoreMinimal.h"
#include "Asset/ImageGenerator/ImageGeneratorOutput.h"
#include "Widgets/SCompoundWidget.h"

class SComboButton;
class SMultiLineEditableTextBox;
class SWindow;

DECLARE_DELEGATE_TwoParams(FOnGeneratedTexture, const FSoftObjectPath&, const FText&);
DECLARE_DELEGATE_OneParam(FOnGeneratedImages, const TArray<FString>&);

enum class EImageGeneratorMode : uint8
{
	Single,
	Sheet,
	Independent
};

class SImageGenerator : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SImageGenerator)
		: _Mode(EImageGeneratorMode::Single), _OutputCount(4), _MaxOutputs(16), _FixedOutputs(false)
	{}
		SLATE_ARGUMENT(FString, Prompt)
		SLATE_ARGUMENT(FString, Directory)
		SLATE_ARGUMENT(FString, ContentPath)
		SLATE_ARGUMENT(FString, Name)
		SLATE_ARGUMENT(FImageGeneratorOptions, Options)
		SLATE_ARGUMENT(EImageGeneratorMode, Mode)
		SLATE_ARGUMENT(int32, OutputCount)
		SLATE_ARGUMENT(int32, MaxOutputs)
		SLATE_ARGUMENT(FString, Descriptions)
		SLATE_ARGUMENT(bool, FixedOutputs)
		SLATE_EVENT(FOnGeneratedTexture, OnGeneratedTexture)
		SLATE_EVENT(FOnGeneratedImages, OnGeneratedImages)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	static void OpenWindow();
	static void CloseWindow();
	static void CloseWindow(const TSharedRef<SWindow>& InWindow);
	static TSharedRef<SWindow> MakeWindow(const FArguments& InArgs);

private:
	struct FBatch;

	FReply BrowseDirectory();
	TSharedRef<SWidget> MakeContentPathPicker();
	void SelectContentPath(const FString& InPath);
	FText GetModelLabel() const;
	bool IsIdle() const;
	FReply Generate();
	FReply Cancel();
	void CancelRequest();
	void OnWindowClosed(const TSharedRef<SWindow>& InWindow);
	void PlanIndependentImages();
	void RequestNextImage();
	void CompleteImage(TArray<uint8> InPng, FText InError);
	bool SaveImage(const TArray<uint8>& InPng, FSoftObjectPath& OutTexture);
	void FinishBatch();

	static TWeakPtr<SWindow> Window;

	TSharedPtr<SMultiLineEditableTextBox> PromptBox;
	TSharedPtr<SComboButton> ContentPathButton;
	FString Directory;
	FString ContentPath;
	FString Name;
	FImageGeneratorOptions Options;
	FOnGeneratedTexture OnGeneratedTexture;
	FText Status;
	FOnGeneratedImages OnGeneratedImages;
	TSharedPtr<FBatch> Batch;
	EImageGeneratorMode Mode = EImageGeneratorMode::Single;
	int32 OutputCount = 4;
	int32 MaxOutputs = 16;
	FString Descriptions;
	bool bImportToUE = false;
	bool bFixedOutputs = false;
};
