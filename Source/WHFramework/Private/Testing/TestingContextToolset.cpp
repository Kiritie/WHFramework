#include "Testing/TestingContextToolset.h"

#include "Ability/Inventory/InventoryPickupActor.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/LocalPlayer.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Testing/TestingPlayerContext.h"
#include "Testing/TestingSessionSubsystem.h"

namespace
{
	template <typename F>
	FString WithPlayerSession(const FString& PlayerContext, F&& Operation)
	{
		APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
		if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
		ULocalPlayer* Player = Controller->GetLocalPlayer();
		UTestingSessionSubsystem* Session = Player ? Player->GetSubsystem<UTestingSessionSubsystem>() : nullptr;
		return Session ? FTestingPlayerContext::Serialize(Operation(*Session, *Controller)) :
			FTestingPlayerContext::DescribeError(TEXT("The local player testing session is unavailable."));
	}
}

FString UTestingContextToolset::ListPlayerContexts()
{
	return FTestingPlayerContext::Serialize(FTestingPlayerContext::DescribePlayers());
}

FString UTestingContextToolset::GetObjectsInSphere(FVector Center, float Radius, bool bUsePlayerCenter, const FString& PlayerContext)
{
	const APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	if (bUsePlayerCenter)
	{
		const APawn* Pawn = Controller->GetPawn();
		if (!Pawn) return FTestingPlayerContext::DescribeError(TEXT("The local player has no possessed pawn."));
		Center = Pawn->GetActorLocation();
	}
	if (Center.ContainsNaN() || !FMath::IsFinite(Radius) || Radius <= 0.f)
	{
		return FTestingPlayerContext::DescribeError(TEXT("The sphere requires a finite center and a positive finite radius."));
	}

	TArray<FOverlapResult> Overlaps;
	const FCollisionQueryParams Query(SCENE_QUERY_STAT(TestingObjectsInSphere), false);
	Controller->GetWorld()->OverlapMultiByObjectType(Overlaps, Center, FQuat::Identity,
		FCollisionObjectQueryParams(FCollisionObjectQueryParams::AllObjects), FCollisionShape::MakeSphere(Radius), Query);

	const auto EncodePosition = [](const FVector& Position)
	{
		const TSharedRef<FJsonObject> Value = MakeShared<FJsonObject>();
		Value->SetNumberField(TEXT("x"), Position.X);
		Value->SetNumberField(TEXT("y"), Position.Y);
		Value->SetNumberField(TEXT("z"), Position.Z);
		return Value;
	};
	TSet<const AActor*> Seen;
	TArray<TSharedPtr<FJsonValue>> Objects;
	for (const FOverlapResult& Overlap : Overlaps)
	{
		const AActor* Actor = Overlap.GetActor();
		if (!IsValid(Actor)) continue;
		bool bAlreadySeen = false;
		Seen.Add(Actor, &bAlreadySeen);
		if (bAlreadySeen) continue;

		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("actor"), Actor->GetPathName());
		Object->SetStringField(TEXT("class"), Actor->GetClass()->GetPathName());
		Object->SetObjectField(TEXT("position"), EncodePosition(Actor->GetActorLocation()));
		Object->SetBoolField(TEXT("hidden"), Actor->IsHidden());
		if (const AInventoryPickupActor* Pickup = Cast<AInventoryPickupActor>(Actor))
		{
			Object->SetStringField(TEXT("pickupId"), Pickup->GetInventoryId().ToString());
			Object->SetStringField(TEXT("itemId"), Pickup->GetPublicItemId().ToString());
			Object->SetNumberField(TEXT("count"), Pickup->GetPublicCount());
		}
		Objects.Add(MakeShared<FJsonValueObject>(Object));
	}
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	Result->SetObjectField(TEXT("center"), EncodePosition(Center));
	Result->SetNumberField(TEXT("radius"), Radius);
	Result->SetArrayField(TEXT("objects"), Objects);
	return FTestingPlayerContext::Serialize(Result);
}

FString UTestingContextToolset::BeginPlayerTestingSession(const FString& Goal, const FString& PlayerContext)
{
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.Begin(Controller, Goal);
	});
}

FString UTestingContextToolset::AppendPlayerTestingEvidence(const FString& SessionId, const FString& Kind, const FString& Operation, const FString& DetailsJson, const FString& PlayerContext)
{
	FGuid Id;
	if (!FGuid::Parse(SessionId, Id)) return FTestingPlayerContext::DescribeError(TEXT("Invalid testing session ID."));
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.Append(Controller, Id, Kind, Operation, DetailsJson);
	});
}

FString UTestingContextToolset::CapturePlayerTestingFrame(const FString& SessionId, const FString& Reason, bool bIncludeSlateOverlay, const FString& PlayerContext)
{
	FGuid Id;
	if (!FGuid::Parse(SessionId, Id)) return FTestingPlayerContext::DescribeError(TEXT("Invalid testing session ID."));
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.CaptureFrame(Controller, Id, Reason, bIncludeSlateOverlay);
	});
}

FString UTestingContextToolset::EndPlayerTestingSession(const FString& SessionId, const FString& Outcome, const FString& PlayerContext)
{
	FGuid Id;
	if (!FGuid::Parse(SessionId, Id)) return FTestingPlayerContext::DescribeError(TEXT("Invalid testing session ID."));
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.End(Controller, Id, Outcome);
	});
}
