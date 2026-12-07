#include "Asset/ImageGenerator/SImageGenerator.h"

#include "AI/AIRequestSession.h"
#include "AI/Generation/AIModelSettings.h"
#include "AI/Providers/OpenAI/OpenAIImageRequest.h"
#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "ObjectTools.h"
#include "Serialization/JsonSerializer.h"
#include "WebRequest/WebRequestManager.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "ImageGeneratorBatch"

struct SImageGenerator::FBatch
{
	FGuid Id = FGuid::NewGuid();
	FGuid ImageRequest;
	EImageGeneratorMode Mode = EImageGeneratorMode::Single;
	FAIModelProfile ImageProfile;
	FImageGeneratorOptions Options;
	FString Prompt;
	TArray<FString> Notes;
	TArray<FString> PlannedPrompts;
	TArray<FImageGeneratorOutput> Outputs;
	TArray<FString> Files;
	FIntPoint Grid = FIntPoint(1, 1);
	FSoftObjectPath LastTexture;
	TSharedPtr<FAIRequestSession, ESPMode::ThreadSafe> Planner;
	bool bImport = false;
};

bool SImageGenerator::IsIdle() const
{
	return !Batch.IsValid();
}

FReply SImageGenerator::Generate()
{
	if (!IsIdle()) return FReply::Handled();
	const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Image);
	if (!Profile || Profile->GetRequestAdapter() != TEXT("OpenAI"))
	{
		Status = LOCTEXT("MissingProfile", "Select an image profile using the OpenAI adapter in Project Settings > AI Model.");
		return FReply::Handled();
	}
	const FString Prompt = PromptBox->GetText().ToString().TrimStartAndEnd();
	if (Prompt.IsEmpty())
	{
		Status = LOCTEXT("MissingPrompt", "Enter a prompt.");
		return FReply::Handled();
	}
	const FString ImportFolder = bImportToUE ? ContentPath.TrimStartAndEnd() : FString();
	if (bImportToUE && ImportFolder.IsEmpty())
	{
		Status = LOCTEXT("MissingImportFolder", "Choose a UE content folder or turn off Import to UE.");
		return FReply::Handled();
	}

	const TSharedRef<FBatch> Next = MakeShared<FBatch>();
	Next->Mode = OnGeneratedTexture.IsBound() ? EImageGeneratorMode::Single : Mode;
	Next->ImageProfile = *Profile;
	Next->Options = Options;
	Next->Prompt = Prompt;
	Next->bImport = bImportToUE;
	const int32 Count = Next->Mode == EImageGeneratorMode::Single ? 1 : OutputCount;
	FText Error;
	if (!Options.Validate(Error))
	{
		Status = MoveTemp(Error);
		return FReply::Handled();
	}
	if (Count < 1 || Count > MaxOutputs || (Next->Mode != EImageGeneratorMode::Single && Count < 2))
	{
		Status = FText::Format(LOCTEXT("InvalidCount", "Choose between 2 and {0} images."), FText::AsNumber(MaxOutputs));
		return FReply::Handled();
	}
	if (Count > 1)
	{
		Descriptions.ParseIntoArrayLines(Next->Notes, false);
		while (!Next->Notes.IsEmpty() && Next->Notes.Last().TrimStartAndEnd().IsEmpty()) Next->Notes.Pop();
		if (Next->Notes.Num() > Count)
		{
			Status = LOCTEXT("TooManyNotes", "Use at most one note per output image.");
			return FReply::Handled();
		}
	}

	FString BaseName = Name.TrimStartAndEnd();
	BaseName.RemoveFromEnd(TEXT(".png"));
	if (BaseName.IsEmpty())
	{
		Status = LOCTEXT("MissingName", "Enter an output name.");
		return FReply::Handled();
	}
	for (int32 Index = 0; Index < Count; ++Index)
	{
		FString Filename = Count == 1 ? BaseName : FString::Printf(TEXT("%s_%02d"), *BaseName, Index + 1);
		if (Next->Notes.IsValidIndex(Index))
		{
			const FString Note = Next->Notes[Index].TrimStartAndEnd();
			if (!Note.IsEmpty() && Note.Len() <= 24)
			{
				Filename += TEXT("_") + ObjectTools::SanitizeObjectName(Note);
			}
		}
		FImageGeneratorOutput& Output = Next->Outputs.Emplace_GetRef();
		if (!Output.Resolve(Directory, ImportFolder, Filename, OnGeneratedTexture.IsBound() || OnGeneratedImages.IsBound(), Error))
		{
			Status = MoveTemp(Error);
			return FReply::Handled();
		}
	}
	if (Next->Mode == EImageGeneratorMode::Sheet)
	{
		Next->Grid.X = FMath::CeilToInt(FMath::Sqrt(static_cast<float>(Count)));
		Next->Grid.Y = FMath::DivideAndRoundUp(Count, Next->Grid.X);
	}
	Batch = Next;
	if (Next->Mode == EImageGeneratorMode::Independent) PlanIndependentImages();
	else RequestNextImage();
	return FReply::Handled();
}

void SImageGenerator::PlanIndependentImages()
{
	const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Language);
	if (!Profile)
	{
		Status = LOCTEXT("MissingPlanner", "Choose a language model in Project Settings to plan distinct images.");
		Batch.Reset();
		return;
	}
	FAIRequestSettings Settings;
	Settings.Endpoint = Profile->Endpoint;
	Settings.Model = Profile->Model;
	Settings.KeyEnvironmentVariable = Profile->KeyEnvironmentVariable;
	Settings.TimeoutSeconds = Profile->TimeoutSeconds;
	Settings.MaxInputBytes = Profile->MaxInputBytes;
	Settings.MaxResponseBytes = Profile->MaxResponseBytes;
	Settings.MaxOutputTokens = FMath::Min(Profile->MaxOutputTokens, 4096);
	FAIRequestInput Input;
	Input.Instructions = TEXT("Plan a batch of distinct images. Each item is one standalone image, never a collage. "
		"Respect the intended count and notes. If no variant is prescribed, choose distinct subjects or compositions that satisfy the shared brief. "
		"Return a short subject and composition instruction for each image in order.");
	Input.Prompt = FString::Printf(TEXT("Plan exactly %d images for this shared brief:\n%s"), Batch->Outputs.Num(), *Batch->Prompt);
	for (int32 Index = 0; Index < Batch->Notes.Num(); ++Index)
	{
		Input.Prompt += FString::Printf(TEXT("\nImage %d: %s"), Index + 1, *Batch->Notes[Index]);
	}
	Input.ContextJson = TEXT("{}");
	Input.FunctionName = TEXT("plan_images");
	Input.FunctionDescription = TEXT("Return the ordered image descriptions.");
	Input.ParametersSchemaJson = TEXT(R"({"type":"object","properties":{"images":{"type":"array","items":{"type":"string"}}},"required":["images"],"additionalProperties":false})");
	Batch->Planner = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();
	const FGuid Id = Batch->Id;
	const TWeakPtr<SImageGenerator> WeakPanel = SharedThis(this);
	FText Error;
	if (!Batch->Planner->Start(Profile->GetRequestAdapter(), Settings, Input, Profile->MaxRequests, Profile->SessionOutputTokenBudget,
		[WeakPanel, Id](const FAIRequestResult& Result)
		{
			const TSharedPtr<SImageGenerator> Panel = WeakPanel.Pin();
			if (!Panel || !Panel->Batch || Panel->Batch->Id != Id) return;
			const TSharedPtr<FBatch> Active = Panel->Batch;
			if (Result.Status != EAIRequestStatus::Ready)
			{
				Panel->Status = Result.Message;
				Panel->Batch.Reset();
				return;
			}
			TSharedPtr<FJsonObject> Json;
			const TArray<TSharedPtr<FJsonValue>>* Images = nullptr;
			if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Result.ArgumentsJson), Json) && Json &&
				Json->TryGetArrayField(TEXT("images"), Images) && Images && Images->Num() == Active->Outputs.Num())
			{
				for (const TSharedPtr<FJsonValue>& Image : *Images)
				{
					FString Description;
					if (!Image || !Image->TryGetString(Description) || Description.TrimStartAndEnd().IsEmpty()) break;
					Active->PlannedPrompts.AddUnique(Description.TrimStartAndEnd());
				}
			}
			if (Active->PlannedPrompts.Num() != Active->Outputs.Num())
			{
				Panel->Status = LOCTEXT("InvalidPlan", "The language model returned an incomplete or duplicate image plan.");
				Panel->Batch.Reset();
				return;
			}
			Panel->RequestNextImage();
		}, Error))
	{
		Status = MoveTemp(Error);
		Batch.Reset();
		return;
	}
	Status = LOCTEXT("Planning", "Planning distinct images…");
}

void SImageGenerator::RequestNextImage()
{
	const TSharedRef<FBatch> Active = Batch.ToSharedRef();
	FString Prompt = Active->Prompt;
	FIntPoint RequestSize = Active->Options.Size;
	if (Active->Mode == EImageGeneratorMode::Independent)
	{
		const int32 Index = Active->Files.Num();
		Prompt += TEXT("\nSpecific subject for this request: ") + Active->PlannedPrompts[Index];
		if (bFixedOutputs && Active->Notes.IsValidIndex(Index))
		{
			Prompt += TEXT("\nRender this exact viewing direction for the same subject: ") + Active->Notes[Index];
		}
		Prompt += TEXT("\nRender only this subject as one image.");
	}
	else if (Active->Mode == EImageGeneratorMode::Sheet)
	{
		Prompt += FString::Printf(TEXT("\nPlace exactly %d separate images on one %d-column by %d-row grid in reading order. ")
			TEXT("Use equal cells with no dividers, labels, overlap or gutters. Center each complete subject inside its cell. ")
			TEXT("Keep scale and design consistent when they are views of the same subject. Leave spare cells empty."),
			Active->Outputs.Num(), Active->Grid.X, Active->Grid.Y);
		for (int32 Index = 0; Index < Active->Notes.Num(); ++Index)
		{
			Prompt += FString::Printf(TEXT("\nCell %d: %s"), Index + 1, *Active->Notes[Index]);
		}
		RequestSize = Active->Options.Size == FIntPoint::ZeroValue
			? Active->Grid : FIntPoint(RequestSize.X * Active->Grid.X, RequestSize.Y * Active->Grid.Y);
	}
	FText Error;
	const TWeakPtr<SImageGenerator> WeakPanel = SharedThis(this);
	Active->ImageRequest = FOpenAIImageRequest::Start(Active->ImageProfile, Active->Options.BuildPrompt(Prompt), RequestSize,
		Active->Options.bTransparent, [WeakPanel, Id = Active->Id](TArray<uint8> Png, FText InError)
		{
			const TSharedPtr<SImageGenerator> Panel = WeakPanel.Pin();
			if (Panel && Panel->Batch && Panel->Batch->Id == Id)
			{
				Panel->CompleteImage(MoveTemp(Png), MoveTemp(InError));
			}
		}, Error);
	if (!Active->ImageRequest.IsValid())
	{
		CompleteImage({}, MoveTemp(Error));
		return;
	}
	Status = Active->Mode == EImageGeneratorMode::Independent
		? FText::Format(LOCTEXT("GeneratingImages", "Generating image {0} of {1}…"), Active->Files.Num() + 1, Active->Outputs.Num())
		: LOCTEXT("Generating", "Generating image…");
}

void SImageGenerator::CompleteImage(TArray<uint8> InPng, FText InError)
{
	Batch->ImageRequest.Invalidate();
	if (!InError.IsEmpty() || InPng.IsEmpty())
	{
		const FText Error = InError.IsEmpty() ? LOCTEXT("EmptyImage", "The image request did not return a PNG.") : MoveTemp(InError);
		Status = Batch->Files.IsEmpty() ? Error : FText::Format(LOCTEXT("PartialBatch", "Saved {0} of {1} images. {2}"),
			Batch->Files.Num(), Batch->Outputs.Num(), Error);
		Batch.Reset();
		return;
	}
	if (Batch->Mode == EImageGeneratorMode::Sheet)
	{
		TArray<TArray<uint8>> Tiles;
		FIntPoint TileSize;
		if (!FImageGeneratorOutput::SplitSheet(InPng, Batch->Grid, Batch->Outputs.Num(), Tiles, TileSize, Status))
		{
			Batch.Reset();
			return;
		}
		if (Batch->Options.Size == FIntPoint::ZeroValue) Batch->Options.Size = TileSize;
		for (const TArray<uint8>& Tile : Tiles)
		{
			if (!SaveImage(Tile, Batch->LastTexture)) return;
		}
	}
	else if (!SaveImage(InPng, Batch->LastTexture))
	{
		return;
	}
	if (Batch->Files.Num() == Batch->Outputs.Num()) FinishBatch();
	else RequestNextImage();
}

bool SImageGenerator::SaveImage(const TArray<uint8>& InPng, FSoftObjectPath& OutTexture)
{
	FString Filename;
	OutTexture.Reset();
	Status = Batch->Outputs[Batch->Files.Num()].Save(InPng, Batch->Options, Filename, OutTexture);
	if (Filename.IsEmpty() || (Batch->bImport && OutTexture.IsNull()))
	{
		if (Batch->Outputs.Num() > 1)
		{
			Status = FText::Format(LOCTEXT("PartialSave", "Completed {0} of {1} images. {2}"),
				Batch->Files.Num(), Batch->Outputs.Num(), Status);
		}
		Batch.Reset();
		return false;
	}
	Batch->Files.Add(MoveTemp(Filename));
	return true;
}

void SImageGenerator::FinishBatch()
{
	const TSharedPtr<FBatch> Completed = MoveTemp(Batch);
	if (Completed->Files.Num() > 1)
	{
		Status = Completed->bImport
			? FText::Format(LOCTEXT("BatchImported", "Saved and imported {0} images."), Completed->Files.Num())
			: FText::Format(LOCTEXT("BatchSaved", "Saved {0} PNGs."), Completed->Files.Num());
	}
	const bool bDelivered = OnGeneratedImages.ExecuteIfBound(Completed->Files);
	const bool bDeliveredTexture = !Completed->LastTexture.IsNull() && OnGeneratedTexture.ExecuteIfBound(Completed->LastTexture, Status);
	if (bDelivered || bDeliveredTexture)
	{
		if (const TSharedPtr<SWindow> Owner = FSlateApplication::Get().FindWidgetWindow(SharedThis(this)))
		{
			Owner->RequestDestroyWindow();
		}
	}
}

FReply SImageGenerator::Cancel()
{
	const int32 Saved = Batch ? Batch->Files.Num() : 0;
	CancelRequest();
	Status = FText::Format(LOCTEXT("Cancelled", "Stopped generation. {0} completed images were kept."), Saved);
	return FReply::Handled();
}

void SImageGenerator::CancelRequest()
{
	const TSharedPtr<FBatch> Cancelled = MoveTemp(Batch);
	if (!Cancelled) return;
	if (Cancelled->Planner) Cancelled->Planner->Cancel();
	if (Cancelled->ImageRequest.IsValid())
	{
		if (FWebRequestManager* Transport = FWebRequestManager::GetPtr())
		{
			Transport->CancelWebRequest(Cancelled->ImageRequest);
		}
	}
}

void SImageGenerator::OnWindowClosed(const TSharedRef<SWindow>& InWindow)
{
	CancelRequest();
}

#undef LOCTEXT_NAMESPACE
