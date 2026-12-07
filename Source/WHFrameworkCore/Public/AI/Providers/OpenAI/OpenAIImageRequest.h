#pragma once

#include "CoreMinimal.h"

struct FAIModelProfile;
struct FWebRequestTransferResult;

class WHFRAMEWORKCORE_API FOpenAIImageRequest
{
public:
	using FCompletion = TFunction<void(TArray<uint8> InPng, FText InError)>;

	static FGuid Start(const FAIModelProfile& InProfile, const FString& InPrompt, const FIntPoint& InCanvas,
		bool bInTransparent, FCompletion InOnComplete, FText& OutError);

private:
	static void Complete(const FWebRequestTransferResult& InResponse, const FCompletion& InOnComplete);
};
