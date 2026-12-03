#include "Character/Generation/SCharacterGenerationPanel.h"

#include "Asset/Authoring/SAssetAuthoringAIPanel.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "CharacterGenerationPanel"

namespace
{
	constexpr float TripoPollInterval = 3.0f;
	constexpr double TripoPollDuration = 15.0 * 60.0;

	bool IsTripoGlb(const TArray<uint8>& Bytes)
	{
		if (Bytes.Num() < 20 || Bytes[0] != 'g' || Bytes[1] != 'l' || Bytes[2] != 'T' || Bytes[3] != 'F')
		{
			return false;
		}
		const auto ReadUint32 = [&Bytes](int32 Offset)
		{
			return uint32(Bytes[Offset]) | (uint32(Bytes[Offset + 1]) << 8) |
				(uint32(Bytes[Offset + 2]) << 16) | (uint32(Bytes[Offset + 3]) << 24);
		};
		return ReadUint32(4) == 2 && ReadUint32(8) == uint32(Bytes.Num());
	}
}

void SCharacterGenerationPanel::Construct(const FArguments& InArgs)
{
	CanGenerate = InArgs._CanGenerate;
	ImportModel = InArgs._ImportModel;
	Status = LOCTEXT("InitialStatus", "Generate a textured model and import it into this character asset.");
	const TSharedRef<SMultiLineEditableTextBox> Prompt = SAssignNew(Description, SMultiLineEditableTextBox)
		.HintText(LOCTEXT("PromptHint", "Describe the character or creature to generate"))
		.AutoWrapText(true)
		.IsReadOnly_Lambda([this] { return bBusy || !TaskId.IsEmpty(); });
	const TSharedRef<SWrapBox> Actions = SAssetAuthoringAIPanel::MakeActions();
	Actions->AddSlot()
	[
		SNew(SButton)
		.Text_Lambda([this]
		{
			return TaskId.IsEmpty() ? LOCTEXT("Generate", "Generate Textured Model") : LOCTEXT("Resume", "Resume and Import");
		})
		.IsEnabled_Lambda([this]
		{
			return !bBusy && CanGenerate && CanGenerate() &&
				(!TaskId.IsEmpty() || !Description->GetText().ToString().TrimStartAndEnd().IsEmpty());
		})
		.OnClicked(this, &SCharacterGenerationPanel::GenerateOrResume)
	];
	ChildSlot
	[
		SNew(SAssetAuthoringAIPanel)
		.Options()
		[
			SNew(STextBlock).AutoWrapText(true).Text_Lambda([]
			{
				const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Geometry);
				return !Profile || Profile->Model.TrimStartAndEnd().IsEmpty()
					? LOCTEXT("MissingModel", "Choose a geometry model profile in Project Settings > AI Model.")
					: FText::Format(LOCTEXT("RequestOptions", "Generate a GLB with PBR textures using {0} / {1}."),
						FText::FromName(Profile->Provider), FText::FromString(Profile->Model));
			})
		]
		.Prompt()[Prompt]
		.Actions()[Actions]
		.AfterActions()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this] { return Status; })]
		]
	];
}

SCharacterGenerationPanel::~SCharacterGenerationPanel()
{
	if (Request)
	{
		Request->OnProcessRequestComplete().Unbind();
		Request->CancelRequest();
	}
}

FReply SCharacterGenerationPanel::GenerateOrResume()
{
	if (bBusy || !CanGenerate || !CanGenerate())
	{
		return FReply::Handled();
	}
	bBusy = true;
	PollUntil = FPlatformTime::Seconds() + TripoPollDuration;
	if (!TaskId.IsEmpty())
	{
		Poll();
		return FReply::Handled();
	}
	const FString Prompt = Description->GetText().ToString();
	if (Prompt.TrimStartAndEnd().IsEmpty() || Prompt.Len() > 1024)
	{
		Finish(LOCTEXT("PromptLength", "Enter a description between 1 and 1024 characters."));
		return FReply::Handled();
	}
	const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Geometry);
	if (!Profile || Profile->Model.TrimStartAndEnd().IsEmpty())
	{
		Finish(LOCTEXT("MissingModel", "Choose a geometry model profile in Project Settings > AI Model."));
		return FReply::Handled();
	}
	if (Profile->GetRequestAdapter() != TEXT("Tripo"))
	{
		Finish(FText::Format(LOCTEXT("UnsupportedAdapter", "The geometry adapter {0} is unavailable."),
			FText::FromName(Profile->GetRequestAdapter())));
		return FReply::Handled();
	}
	TaskProfile = *Profile;
	TaskProfile.Endpoint.TrimStartAndEndInline();
	while (TaskProfile.Endpoint.RemoveFromEnd(TEXT("/"))) {}
	if (!TaskProfile.Endpoint.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
	{
		Finish(LOCTEXT("MissingEndpoint", "Set an HTTPS endpoint for the selected geometry model profile."));
		return FReply::Handled();
	}
	const TSharedPtr<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("prompt"), Prompt);
	Body->SetStringField(TEXT("model"), TaskProfile.Model.TrimStartAndEnd());
	Body->SetBoolField(TEXT("texture"), true);
	Body->SetBoolField(TEXT("pbr"), true);
	Body->SetBoolField(TEXT("export_uv"), false);
	Status = LOCTEXT("Submitting", "Submitting the Tripo generation task...");
	SendApi(TEXT("/generation/text-to-model"), Body, [this](const FJsonObject& Data)
	{
		FString Id;
		FGuid ParsedId;
		if (!Data.TryGetStringField(TEXT("task_id"), Id) || !FGuid::ParseExact(Id, EGuidFormats::DigitsWithHyphens, ParsedId))
		{
			Finish(LOCTEXT("MissingTask", "Tripo did not return a valid task ID. Check the task status on the Tripo platform."));
			return;
		}
		TaskId = MoveTemp(Id);
		Poll();
	});
	return FReply::Handled();
}

void SCharacterGenerationPanel::SendApi(const FString& Route, const TSharedPtr<FJsonObject>& Body, FApiResult OnResult)
{
	const FString KeyVariable = TaskProfile.KeyEnvironmentVariable.TrimStartAndEnd();
	const FString Key = KeyVariable.IsEmpty() ? FString() : FPlatformMisc::GetEnvironmentVariable(*KeyVariable).TrimStartAndEnd();
	if (Key.IsEmpty())
	{
		Finish(FText::Format(LOCTEXT("MissingKey", "Check the key environment variable ({0}) in Project Settings > AI Model. Set it before starting the editor."),
			FText::FromString(KeyVariable)));
		return;
	}
	Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(TaskProfile.Endpoint + Route);
	Request->SetVerb(Body ? TEXT("POST") : TEXT("GET"));
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnGameThread);
	Request->SetHeader(TEXT("Authorization"), TEXT("Bearer ") + Key);
	Request->SetTimeout(FMath::Clamp(TaskProfile.TimeoutSeconds, 1.0f, 3600.0f));
	if (Body)
	{
		FString Json;
		FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
		if (FTCHARToUTF8(*Json).Length() > FMath::Max(1, TaskProfile.MaxInputBytes))
		{
			Request.Reset();
			Finish(LOCTEXT("RequestTooLarge", "The generation request exceeds the model profile's input limit."));
			return;
		}
		Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
		Request->SetContentAsString(MoveTemp(Json));
	}
	const TWeakPtr<SCharacterGenerationPanel> WeakThis = SharedThis(this);
	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis, OnResult = MoveTemp(OnResult), bSubmission = Body.IsValid()](FHttpRequestPtr, FHttpResponsePtr Response, bool bConnected)
		{
			const TSharedPtr<SCharacterGenerationPanel> Panel = WeakThis.Pin();
			if (!Panel)
			{
				return;
			}
			Panel->Request.Reset();
			if (!bConnected || !Response)
			{
				Panel->Finish(bSubmission
					? LOCTEXT("UnknownSubmission", "The submission result is unknown. Check the task on the Tripo platform before submitting again.")
					: LOCTEXT("QueryConnection", "The connection dropped while checking the Tripo task. You can resume checking the same task."));
				return;
			}
			if (Response->GetContent().Num() > FMath::Max(1, Panel->TaskProfile.MaxResponseBytes))
			{
				Panel->Finish(LOCTEXT("ResponseTooLarge", "The generation service response exceeds the model profile's response limit."));
				return;
			}
			TSharedPtr<FJsonObject> Payload;
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), Payload);
			int32 Code = 0;
			if (Payload)
			{
				Payload->TryGetNumberField(TEXT("code"), Code);
			}
			const TSharedPtr<FJsonObject>* Data = nullptr;
			if (!EHttpResponseCodes::IsOk(Response->GetResponseCode()) || Code != 0 || !Payload ||
				!Payload->TryGetObjectField(TEXT("data"), Data) || !Data->IsValid())
			{
				Panel->Finish(FText::Format(LOCTEXT("ApiError", "Tripo request failed (HTTP {0}, API {1})."),
					FText::AsNumber(Response->GetResponseCode()), FText::AsNumber(Code)));
				return;
			}
			OnResult(**Data);
		});
	const FHttpRequestPtr StartedRequest = Request;
	if (!StartedRequest->ProcessRequest() && Request == StartedRequest)
	{
		StartedRequest->OnProcessRequestComplete().Unbind();
		Request.Reset();
		Finish(LOCTEXT("ApiNotStarted", "Could not start the Tripo request."));
	}
}

void SCharacterGenerationPanel::Poll()
{
	if (FPlatformTime::Seconds() >= PollUntil)
	{
		Finish(LOCTEXT("PollTimeout", "Task polling paused. You can resume checking the same Tripo task."));
		return;
	}
	SendApi(TEXT("/tasks/") + TaskId, nullptr, [this](const FJsonObject& Data) { ReceiveTask(Data); });
}

void SCharacterGenerationPanel::ReceiveTask(const FJsonObject& Data)
{
	FString TaskStatus;
	Data.TryGetStringField(TEXT("status"), TaskStatus);
	if (TaskStatus == TEXT("success"))
	{
		const TSharedPtr<FJsonObject>* Output = nullptr;
		FString ModelUrl;
		if (!Data.TryGetObjectField(TEXT("output"), Output) || !Output->IsValid() ||
			!(*Output)->TryGetStringField(TEXT("model_url"), ModelUrl) ||
			!ModelUrl.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
		{
			TaskId.Reset();
			Finish(LOCTEXT("MissingModelUrl", "The model download link is missing or expired."));
			return;
		}
		Download(ModelUrl);
		return;
	}
	if (TaskStatus == TEXT("failed") || TaskStatus == TEXT("cancelled") ||
		TaskStatus == TEXT("banned") || TaskStatus == TEXT("expired"))
	{
		int32 ErrorCode = 0;
		Data.TryGetNumberField(TEXT("error_code"), ErrorCode);
		TaskId.Reset();
		Finish(FText::Format(LOCTEXT("TaskFailed", "Tripo generation ended ({0}, error code {1})."),
			FText::FromString(TaskStatus), FText::AsNumber(ErrorCode)));
		return;
	}
	int32 Progress = 0;
	Data.TryGetNumberField(TEXT("progress"), Progress);
	Status = FText::Format(LOCTEXT("TaskProgress", "Tripo task progress {0}%"), FText::AsNumber(FMath::Clamp(Progress, 0, 100)));
	const TWeakPtr<SCharacterGenerationPanel> WeakThis = SharedThis(this);
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakThis](float)
	{
		if (const TSharedPtr<SCharacterGenerationPanel> Panel = WeakThis.Pin())
		{
			Panel->Poll();
		}
		return false;
	}), TripoPollInterval);
}

void SCharacterGenerationPanel::Download(const FString& ModelUrl)
{
	Status = LOCTEXT("Downloading", "Downloading the textured GLB...");
	Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(ModelUrl);
	Request->SetVerb(TEXT("GET"));
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnGameThread);
	Request->SetTimeout(180.f);
	const TWeakPtr<SCharacterGenerationPanel> WeakThis = SharedThis(this);
	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis](FHttpRequestPtr, FHttpResponsePtr Response, bool bConnected)
		{
			const TSharedPtr<SCharacterGenerationPanel> Panel = WeakThis.Pin();
			if (!Panel)
			{
				return;
			}
			Panel->Request.Reset();
			if (!bConnected || !Response || !EHttpResponseCodes::IsOk(Response->GetResponseCode()))
			{
				Panel->Finish(LOCTEXT("DownloadFailed", "GLB download failed. You can resume checking the same Tripo task."));
				return;
			}
			if (!IsTripoGlb(Response->GetContent()))
			{
				Panel->Finish(LOCTEXT("InvalidGlb", "The downloaded file is not a valid GLB 2.0 file."));
				return;
			}
			const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("CharacterGeneration/Tripo"));
			const FString Filename = Directory / (Panel->TaskId + TEXT(".glb"));
			if (!FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*Directory) ||
				!FFileHelper::SaveArrayToFile(Response->GetContent(), *Filename))
			{
				Panel->Finish(LOCTEXT("SaveFailed", "Could not save the downloaded GLB."));
				return;
			}
			FString Error;
			if (!Panel->ImportModel || !Panel->ImportModel(Filename, Error))
			{
				Panel->Finish(FText::Format(LOCTEXT("ImportFailed", "Character data import could not be completed. {0}"),
					FText::FromString(Error)));
				return;
			}
			Panel->TaskId.Reset();
			Panel->Finish(LOCTEXT("ImportSucceeded", "Imported the textured GLB into this character asset."));
		});
	const FHttpRequestPtr StartedRequest = Request;
	if (!StartedRequest->ProcessRequest() && Request == StartedRequest)
	{
		StartedRequest->OnProcessRequestComplete().Unbind();
		Request.Reset();
		Finish(LOCTEXT("DownloadNotStarted", "Could not start the GLB download."));
	}
}

void SCharacterGenerationPanel::Finish(FText InStatus)
{
	Status = MoveTemp(InStatus);
	bBusy = false;
}

#undef LOCTEXT_NAMESPACE
