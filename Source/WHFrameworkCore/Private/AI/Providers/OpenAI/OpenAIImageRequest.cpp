#include "AI/Providers/OpenAI/OpenAIImageRequest.h"

#include "AI/Generation/AIModelCredential.h"
#include "AI/Generation/AIModelSettings.h"
#include "Dom/JsonObject.h"
#include "Misc/Base64.h"
#include "Serialization/JsonSerializer.h"
#include "WebRequest/WebRequestManager.h"

#define LOCTEXT_NAMESPACE "OpenAIImageRequest"

FGuid FOpenAIImageRequest::Start(const FAIModelProfile& InProfile, const FString& InPrompt, const FIntPoint& InCanvas,
	bool bInTransparent, FCompletion InOnComplete, FText& OutError)
{
	if (InProfile.Model.TrimStartAndEnd().IsEmpty() || !InProfile.Endpoint.StartsWith(TEXT("https://")) ||
		InProfile.Endpoint.Contains(TEXT("@")) || InProfile.Endpoint.Contains(TEXT("?")) || InProfile.Endpoint.Contains(TEXT("#")))
	{
		OutError = LOCTEXT("InvalidProfile", "Configure the image model and an HTTPS image generation endpoint in Project Settings > AI Model.");
		return FGuid();
	}

	FWebRequestManager* Transport = FWebRequestManager::GetPtr();
	if (!Transport)
	{
		OutError = LOCTEXT("NoTransport", "The WebRequest manager is unavailable.");
		return FGuid();
	}

	const FString Credential = UE::WHFramework::AI::ResolveModelCredential(InProfile.KeyEnvironmentVariable);
	if (Credential.IsEmpty() || Credential.Contains(TEXT("\r")) || Credential.Contains(TEXT("\n")))
	{
		OutError = FText::Format(LOCTEXT("MissingKey", "Set a valid API key for {0} in Project Settings > AI Model or in its environment variable."),
			FText::FromString(InProfile.KeyEnvironmentVariable));
		return FGuid();
	}

	const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("model"), InProfile.Model);
	Body->SetStringField(TEXT("prompt"), InPrompt);
	Body->SetNumberField(TEXT("n"), 1);
	Body->SetStringField(TEXT("output_format"), TEXT("png"));
	if (InCanvas != FIntPoint::ZeroValue)
	{
		const TCHAR* Size = TEXT("1024x1024");
		if (InCanvas.X > InCanvas.Y)
		{
			Size = TEXT("1536x1024");
		}
		else if (InCanvas.X < InCanvas.Y)
		{
			Size = TEXT("1024x1536");
		}
		Body->SetStringField(TEXT("size"), Size);
	}
	if (bInTransparent)
	{
		Body->SetStringField(TEXT("background"), TEXT("transparent"));
	}
	FString Payload;
	FJsonSerializer::Serialize(Body, TJsonWriterFactory<>::Create(&Payload));

	FParameterMap Headers;
	Headers.Add(TEXT("Authorization"), TEXT("Bearer ") + Credential);
	FWebRequestOptions Options;
	Options.TimeoutSeconds = InProfile.TimeoutSeconds;
	Options.MaxRequestBytes = InProfile.MaxInputBytes;
	Options.MaxResponseBytes = InProfile.MaxResponseBytes;
	const FGuid RequestId = Transport->SendWebRequestWithOptions(InProfile.Endpoint, EWebRequestMethod::Post,
		MoveTemp(Headers), Payload, Options, [OnComplete = MoveTemp(InOnComplete)](FWebRequestTransferResult Response)
		{
			Complete(Response, OnComplete);
		});
	if (!RequestId.IsValid())
	{
		OutError = LOCTEXT("RequestRejected", "The image request could not start. Check the model endpoint and request limits.");
	}
	return RequestId;
}

void FOpenAIImageRequest::Complete(const FWebRequestTransferResult& InResponse, const FCompletion& InOnComplete)
{
	if (!InResponse.bSucceeded)
	{
		FText Error;
		if (InResponse.bResponseTooLarge)
		{
			Error = LOCTEXT("ResponseLimit", "The image response exceeded the byte limit in the model profile.");
		}
		else if (InResponse.bTimedOut)
		{
			Error = LOCTEXT("Timeout", "The image request timed out. The service may still complete the request.");
		}
		else if (InResponse.StatusCode > 0)
		{
			Error = FText::Format(LOCTEXT("HttpError", "Image generation failed (HTTP {0}). Request ID: {1}"),
				FText::AsNumber(InResponse.StatusCode), FText::FromString(InResponse.ServerRequestId));
		}
		else
		{
			Error = LOCTEXT("TransportError", "The connection ended before an image was received.");
		}
		InOnComplete({}, MoveTemp(Error));
		return;
	}

	if (InResponse.Body.IsEmpty())
	{
		InOnComplete({}, LOCTEXT("EmptyImageResponse", "The service returned an empty image response."));
		return;
	}
	const FUTF8ToTCHAR Converted(reinterpret_cast<const UTF8CHAR*>(InResponse.Body.GetData()), InResponse.Body.Num());
	const FString Json(Converted.Length(), Converted.Get());
	TSharedPtr<FJsonObject> Root;
	const TArray<TSharedPtr<FJsonValue>>* Images = nullptr;
	const TSharedPtr<FJsonObject>* Image = nullptr;
	FString Base64;
	TArray<uint8> Png;
	if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) && Root.IsValid() &&
		Root->TryGetArrayField(TEXT("data"), Images) && Images->Num() == 1 && (*Images)[0]->TryGetObject(Image) &&
		Image && Image->IsValid() && (*Image)->TryGetStringField(TEXT("b64_json"), Base64) && FBase64::Decode(Base64, Png) && !Png.IsEmpty())
	{
		InOnComplete(MoveTemp(Png), FText::GetEmpty());
		return;
	}
	InOnComplete({}, LOCTEXT("InvalidImageResponse", "The service returned no valid image data."));
}

#undef LOCTEXT_NAMESPACE
