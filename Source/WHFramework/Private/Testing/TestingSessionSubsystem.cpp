#include "Testing/TestingSessionSubsystem.h"

#include "Dom/JsonObject.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "ImageUtils.h"
#include "Input/TestingPlayerInputSubsystem.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Slate/SceneViewport.h"
#include "UnrealClient.h"
#include "Widgets/SViewport.h"

void UTestingSessionSubsystem::Deinitialize()
{
	if (SessionId.IsValid()) Close(TEXT("player_left"));
	Super::Deinitialize();
}

TSharedRef<FJsonObject> UTestingSessionSubsystem::Begin(APlayerController& Controller, const FString& Goal)
{
	if (SessionId.IsValid()) return MakeResult(false, TEXT("End the existing testing session first."));
	if (Goal.TrimStartAndEnd().IsEmpty() || !Controller.GetPawn() || !Controller.GetWorld())
	{
		return MakeResult(false, TEXT("A play goal and a possessed player are required."));
	}
	SessionId = FGuid::NewGuid();
	Directory = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation"), TEXT("GameTesting"), SessionId.ToString()));
	SessionController = &Controller;
	SessionPawn = Controller.GetPawn();
	SessionWorld = Controller.GetWorld();
	WorldPath = Controller.GetWorld()->GetPathName();
	PawnPath = Controller.GetPawn()->GetPathName();
	const TSharedRef<FJsonObject> Details = MakeShared<FJsonObject>();
	Details->SetStringField(TEXT("goal"), Goal);
	if (!IFileManager::Get().MakeDirectory(*Directory, true) || !Write(TEXT("session"), TEXT("begin"), Details))
	{
		SessionId.Invalidate();
		return MakeResult(false, TEXT("The play record could not be opened."));
	}
	Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UTestingSessionSubsystem::Tick));
	return MakeResult(true);
}

TSharedRef<FJsonObject> UTestingSessionSubsystem::Append(APlayerController& Controller, const FGuid& Id, const FString& Kind, const FString& Operation, const FString& DetailsJson)
{
	if (!Matches(Controller, Id)) return MakeExpiredSessionResult();
	if (Kind != TEXT("observation") && Kind != TEXT("action") && Kind != TEXT("result") && Kind != TEXT("error"))
	{
		return MakeResult(false, TEXT("Kind must be observation, action, result or error."));
	}
	TSharedPtr<FJsonObject> Details;
	if (Operation.IsEmpty() || DetailsJson.Len() > 262144 ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(DetailsJson), Details) || !Details.IsValid())
	{
		return MakeResult(false, TEXT("An operation name and a JSON object of at most 262144 characters are required."));
	}
	const bool bWritten = Write(Kind, Operation, Details.ToSharedRef());
	return MakeResult(bWritten, bWritten ? FString() : TEXT("The evidence could not be written."));
}

TSharedRef<FJsonObject> UTestingSessionSubsystem::CaptureFrame(APlayerController& Controller, const FGuid& Id, const FString& Reason, bool bIncludeSlateOverlay)
{
	if (!Matches(Controller, Id)) return MakeExpiredSessionResult();
	if (Reason.TrimStartAndEnd().IsEmpty()) return MakeResult(false, TEXT("Provide a reason for capturing the viewport."));
	UGameViewportClient* Client = Controller.GetWorld()->GetGameViewport();
	FViewport* Viewport = Client ? Client->GetGameViewport() : nullptr;
	if (!Viewport) return MakeResult(false, TEXT("The game viewport is unavailable."));
	FIntPoint ViewportSize = Viewport->GetSizeXY();
	TSharedPtr<SViewport> ViewportWidget;
	if (bIncludeSlateOverlay)
	{
		ViewportWidget = Client->GetGameViewportWidget();
		if (!ViewportWidget || !FSlateApplication::IsInitialized())
		{
			return MakeResult(false, TEXT("The game viewport has no available Slate presentation."));
		}
		const FVector2D Size = ViewportWidget->GetTickSpaceGeometry().GetAbsoluteSize();
		ViewportSize = FIntPoint(FMath::RoundToInt(Size.X), FMath::RoundToInt(Size.Y));
	}
	if (ViewportSize.X <= 0 || ViewportSize.Y <= 0) return MakeResult(false, TEXT("The game viewport is empty."));
	const ULocalPlayer* Player = GetLocalPlayer();
	const FVector2D TopLeft = Player->Origin;
	const FVector2D BottomRight = Player->Origin + Player->Size;
	const FIntRect Rect(
		FMath::Clamp(FMath::RoundToInt(TopLeft.X * ViewportSize.X), 0, ViewportSize.X),
		FMath::Clamp(FMath::RoundToInt(TopLeft.Y * ViewportSize.Y), 0, ViewportSize.Y),
		FMath::Clamp(FMath::RoundToInt(BottomRight.X * ViewportSize.X), 0, ViewportSize.X),
		FMath::Clamp(FMath::RoundToInt(BottomRight.Y * ViewportSize.Y), 0, ViewportSize.Y));
	TArray<FColor> Pixels;
	FIntVector Size(Rect.Width(), Rect.Height(), 0);
	if (Size.X <= 0 || Size.Y <= 0) return MakeResult(false, TEXT("The local player viewport region is empty."));
	const bool bCaptured = bIncludeSlateOverlay ?
		FSlateApplication::Get().TakeScreenshot(ViewportWidget.ToSharedRef(), Rect, Pixels, Size) :
		GetViewportScreenShot(Viewport, Pixels, Rect);
	if (!bCaptured || Size.X <= 0 || Size.Y <= 0 || Pixels.Num() != Size.X * Size.Y)
	{
		return MakeResult(false, TEXT("The player viewport did not return a complete frame."));
	}
	const FString Path = FPaths::Combine(Directory, FGuid::NewGuid().ToString() + TEXT(".png"));
	for (FColor& Pixel : Pixels) Pixel.A = 255;
	TArray64<uint8> Png;
	FImageUtils::PNGCompressImageArray(Size.X, Size.Y, TArrayView64<const FColor>(Pixels.GetData(), Pixels.Num()), Png);
	if (Png.IsEmpty() || !FFileHelper::SaveArrayToFile(Png, *Path))
	{
		return MakeResult(false, TEXT("The viewport frame could not be saved."));
	}
	const TSharedRef<FJsonObject> Details = MakeShared<FJsonObject>();
	Details->SetStringField(TEXT("path"), Path);
	Details->SetStringField(TEXT("reason"), Reason);
	Details->SetNumberField(TEXT("width"), Size.X);
	Details->SetNumberField(TEXT("height"), Size.Y);
	Details->SetBoolField(TEXT("includesSlateOverlay"), bIncludeSlateOverlay);
	const bool bWritten = Write(TEXT("screenshot"), TEXT("viewport"), Details);
	const TSharedRef<FJsonObject> Result = MakeResult(bWritten, bWritten ? FString() : TEXT("The frame was saved, but the evidence link could not be written."));
	Result->SetObjectField(TEXT("frame"), Details);
	return Result;
}

TSharedRef<FJsonObject> UTestingSessionSubsystem::End(APlayerController& Controller, const FGuid& Id, const FString& Outcome)
{
	if (!Matches(Controller, Id)) return MakeExpiredSessionResult();
	if (Outcome.TrimStartAndEnd().IsEmpty()) return MakeResult(false, TEXT("Provide the outcome of the play session."));
	const TSharedRef<FJsonObject> Result = MakeResult(true);
	if (!Close(Outcome))
	{
		Result->SetBoolField(TEXT("success"), false);
		Result->SetStringField(TEXT("error"), TEXT("The session ended, but its outcome could not be written."));
	}
	return Result;
}

TSharedRef<FJsonObject> UTestingSessionSubsystem::MakeResult(bool bSuccess, const FString& Error) const
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), bSuccess);
	if (!bSuccess) Result->SetStringField(TEXT("error"), Error);
	if (SessionId.IsValid())
	{
		Result->SetStringField(TEXT("sessionId"), SessionId.ToString());
		Result->SetStringField(TEXT("recordPath"), FPaths::Combine(Directory, TEXT("events.jsonl")));
	}
	return Result;
}

TSharedRef<FJsonObject> UTestingSessionSubsystem::MakeExpiredSessionResult() const
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), false);
	Result->SetStringField(TEXT("error"), TEXT("The testing session is no longer current."));
	Result->SetStringField(TEXT("errorCode"), TEXT("testing_session_not_current"));
	Result->SetStringField(TEXT("recovery"), TEXT("Discard the old session ID. After travel or a pawn change, call ListPlayerContexts, select the intended player with a possessed pawn, and call BeginPlayerTestingSession to record the new segment."));
	return Result;
}

bool UTestingSessionSubsystem::Matches(const APlayerController& Controller, const FGuid& Id) const
{
	return Id.IsValid() && Id == SessionId && SessionController.Get() == &Controller &&
		SessionWorld.Get() == Controller.GetWorld() && SessionPawn.IsValid() && SessionPawn.Get() == Controller.GetPawn();
}

bool UTestingSessionSubsystem::Write(const FString& Kind, const FString& Operation, const TSharedRef<FJsonObject>& Details) const
{
	const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
	Row->SetStringField(TEXT("sessionId"), SessionId.ToString());
	Row->SetStringField(TEXT("world"), WorldPath);
	Row->SetStringField(TEXT("pawn"), PawnPath);
	Row->SetStringField(TEXT("timeUtc"), FDateTime::UtcNow().ToIso8601());
	if (const UWorld* World = SessionWorld.Get()) Row->SetNumberField(TEXT("worldSeconds"), World->GetTimeSeconds());
	Row->SetStringField(TEXT("kind"), Kind);
	Row->SetStringField(TEXT("operation"), Operation);
	Row->SetObjectField(TEXT("details"), Details);
	FString Line;
	const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Line);
	return FJsonSerializer::Serialize(Row, Writer) &&
		FFileHelper::SaveStringToFile(Line + LINE_TERMINATOR, *FPaths::Combine(Directory, TEXT("events.jsonl")),
			FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);
}

bool UTestingSessionSubsystem::Close(const FString& Outcome)
{
	if (Ticker.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(Ticker);
	Ticker.Reset();
	const TSharedRef<FJsonObject> Details = MakeShared<FJsonObject>();
	Details->SetStringField(TEXT("outcome"), Outcome);
	const bool bWritten = Write(TEXT("session"), TEXT("end"), Details);
	if (const APlayerController* Controller = SessionController.Get(); Controller && Matches(*Controller, SessionId))
	{
		if (UTestingPlayerInputSubsystem* Input = GetLocalPlayer()->GetSubsystem<UTestingPlayerInputSubsystem>())
		{
			Input->CancelPlayerInputs();
		}
	}
	SessionId.Invalidate();
	SessionController.Reset();
	SessionPawn.Reset();
	SessionWorld.Reset();
	return bWritten;
}

bool UTestingSessionSubsystem::Tick(float)
{
	const APlayerController* Controller = SessionController.Get();
	if (Controller && Controller->GetWorld() == GetWorld() && Matches(*Controller, SessionId)) return true;
	Ticker.Reset();
	Close(TEXT("player_context_changed"));
	return false;
}
