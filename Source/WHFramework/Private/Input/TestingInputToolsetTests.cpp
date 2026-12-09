#if WITH_DEV_AUTOMATION_TESTS

#include "Input/TestingInputToolset.h"

#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "EnhancedPlayerInput.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Input/TestingPlayerInputSubsystem.h"
#include "InputAction.h"
#include "InputMappingContext.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonSerializer.h"
#include "Testing/TestingPlayerContext.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWHTestingPlayerInputTest, "WHFramework.Input.RuntimeTesting", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWHTestingPlayerInputTest::RunTest(const FString& Parameters)
{
	UGameInstance* Instance = NewObject<UGameInstance>(GEngine);
	Instance->InitializeStandalone();
	UWorld* World = Instance->GetWorld();
	ON_SCOPE_EXIT
	{
		Instance->Shutdown();
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UGameViewportClient* Viewport = NewObject<UGameViewportClient>(GEngine);
	FWorldContext& WorldContext = *Instance->GetWorldContext();
	WorldContext.GameViewport = Viewport;
	Viewport->Init(WorldContext, Instance, false);
	ULocalPlayer* Player = NewObject<ULocalPlayer>(GEngine);
	Instance->AddLocalPlayer(Player, FPlatformUserId::CreateFromInternalId(0));
	APlayerController* Controller = World->SpawnActor<APlayerController>();
	APawn* Pawn = World->SpawnActor<APawn>();
	if (!TestNotNull(TEXT("Controller"), Controller) || !TestNotNull(TEXT("Pawn"), Pawn)) return false;
	// 测试世界未初始化关卡 Actor，需显式注册控制器并接上 Enhanced Input。
	World->AddController(Controller);
	Controller->PlayerInput = NewObject<UEnhancedPlayerInput>(Controller);
	Controller->SetPlayer(Player);
	Controller->Possess(Pawn);
	UEnhancedInputLocalPlayerSubsystem* EnhancedInput = Player->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>();
	UTestingPlayerInputSubsystem* TestingInput = Player->GetSubsystem<UTestingPlayerInputSubsystem>();
	if (!TestNotNull(TEXT("Enhanced Input"), EnhancedInput) || !TestNotNull(TEXT("Testing Input"), TestingInput)) return false;
	const FString PlayerContext = FTestingPlayerContext::MakeSnapshot(*Controller)->GetStringField(TEXT("playerContext"));
	if (!TestEqual(TEXT("Runtime player context resolves to the fixture controller"), FTestingPlayerContext::ResolveController(PlayerContext), Controller) ||
		!TestNotNull(TEXT("Active Enhanced Player Input"), EnhancedInput->GetPlayerInput()))
	{
		return false;
	}

	const UInputAction* Move = NewObject<UInputAction>();
	const UInputAction* Jump = NewObject<UInputAction>();
	UInputMappingContext* MappingContext = NewObject<UInputMappingContext>();
	MappingContext->MapKey(Move, EKeys::W);
	MappingContext->MapKey(Jump, EKeys::SpaceBar);
	FModifyContextOptions Options;
	Options.bForceImmediately = true;
	EnhancedInput->AddMappingContext(MappingContext, 0, Options);

	const auto CheckBinding = [this, &PlayerContext](const FString& Key, const UInputAction* ExpectedAction)
	{
		const FString Json = UTestingInputToolset::GetPlayerInputBindings(Key, PlayerContext);
		TSharedPtr<FJsonObject> Result;
		const TArray<TSharedPtr<FJsonValue>>* Bindings = nullptr;
		if (!TestTrue(TEXT("Binding snapshot"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Result) &&
			Result.IsValid() && Result->TryGetArrayField(TEXT("bindings"), Bindings)))
		{
			return;
		}
		if (TestEqual(*Key, Bindings->Num(), ExpectedAction ? 1 : 0) && ExpectedAction)
		{
			TestEqual(TEXT("Action asset reference"), (*Bindings)[0]->AsObject()->GetStringField(TEXT("action")), ExpectedAction->GetPathName());
		}
	};
	CheckBinding(TEXT("W"), Move);
	CheckBinding(TEXT("Space"), Jump);
	MappingContext->UnmapKey(Move, EKeys::W);
	MappingContext->MapKey(Move, EKeys::Up);
	EnhancedInput->RequestRebuildControlMappings(Options);
	CheckBinding(TEXT("W"), nullptr);
	CheckBinding(TEXT("Up"), Move);
	EnhancedInput->RemoveMappingContext(MappingContext, Options);
	CheckBinding(TEXT("Space"), nullptr);

	const FVector Value(1.0, 0.0, 0.0);
	const FString MoveSession = UTestingInputToolset::BeginPlayerInput(Move, Value, 2.f, PlayerContext);
	FGuid MoveId;
	if (!TestTrue(TEXT("Two seconds returns a session ID"), FGuid::Parse(MoveSession, MoveId))) return false;
	const FString Rejection = UTestingInputToolset::BeginPlayerInput(Jump, Value, 5.f, PlayerContext);
	TSharedPtr<FJsonObject> Failure;
	if (TestTrue(TEXT("Five seconds returns structured failure"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Rejection), Failure) && Failure.IsValid()))
	{
		bool bSuccess = true;
		FString Error;
		TestTrue(TEXT("Timeout failure reports the limit"),
			Failure->TryGetBoolField(TEXT("success"), bSuccess) && !bSuccess &&
			Failure->TryGetStringField(TEXT("error"), Error) && Error.Contains(TEXT("at most two seconds")));
	}
	TestEqual(TEXT("Rejected input preserves the existing session"), TestingInput->GetPlayerInputStatus(MoveId), ETestingInputStatus::Held);
	const FString JumpSession = UTestingInputToolset::BeginPlayerInput(Jump, Value, 2.f, PlayerContext);
	FGuid JumpId;
	TestTrue(TEXT("Rejected input leaves no session for the attempted action"), FGuid::Parse(JumpSession, JumpId));
	TestTrue(TEXT("Original session can still be released"), UTestingInputToolset::EndPlayerInput(MoveSession, PlayerContext));
	TestTrue(TEXT("Jump session can be released"), UTestingInputToolset::EndPlayerInput(JumpSession, PlayerContext));
	return true;
}

#endif
