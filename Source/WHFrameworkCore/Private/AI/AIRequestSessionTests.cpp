#include "AI/AIRequestSession.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
namespace
{
	class FSessionTestRequest final : public IAIRequest
	{
	public:
		bool BuildRequestPayload(const FAIRequestSettings&, const FAIRequestInput&, FString&, FText&) const override { return false; }
		bool Start(const FAIRequestSettings&, const FAIRequestInput&, TFunction<void(const FAIRequestResult&)>, FText&) override { return false; }
		void Cancel() override { bCancelled = true; }
		bool IsRunning() const override { return !bCancelled; }
		bool bCancelled = false;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIRequestSessionCancellationTest, "WHFramework.AI.Session.Cancellation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIRequestSessionValidationTest, "WHFramework.AI.Session.Validation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAIRequestSessionValidationTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FAIRequestSession, ESPMode::ThreadSafe> Session = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();
	FAIRequestSettings Settings;
	Settings.MaxOutputTokens = 100;
	FAIRequestInput Input;
	FText Error;
	TestFalse(TEXT("A provider is required"), Session->Start(NAME_None, Settings, Input, 1, 100, {}, Error));
	TestTrue(TEXT("The error identifies the missing provider"), Error.ToString().Contains(TEXT("provider")));
	TestFalse(TEXT("Zero limits are rejected"), Session->Start(TEXT("TestProvider"), Settings, Input, 0, 0, {}, Error));
	TestTrue(TEXT("The error identifies the required limits"), Error.ToString().Contains(TEXT("positive")));
	TestFalse(TEXT("The output limit must fit the session budget"), Session->Start(TEXT("TestProvider"), Settings, Input, 1, 99, {}, Error));
	TestTrue(TEXT("The error identifies insufficient token budget"), Error.ToString().Contains(TEXT("remaining session token budget")));
	TestEqual(TEXT("Validation failures do not consume requests"), Session->GetRequestsSent(), 0);
	return true;
}

bool FAIRequestSessionCancellationTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FAIRequestSession, ESPMode::ThreadSafe> Session = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();
	const TSharedRef<FSessionTestRequest> Request = MakeShared<FSessionTestRequest>();
	Session->Request = Request;
	Session->Budget.Reserve(100);
	Session->ActiveGeneration = FGuid::NewGuid();
	const FGuid OldGeneration = Session->ActiveGeneration;
	Session->Cancel();
	TestTrue(TEXT("Cancellation reaches the provider"), Request->bCancelled);
	TestEqual(TEXT("Unknown usage retains its reservation"), Session->GetReservedOrSpentTokens(), int64(100));
	Session->Budget.Reserve(50);
	Session->ActiveGeneration = FGuid::NewGuid();
	FAIRequestResult LateResult;
	LateResult.Status = EAIRequestStatus::Ready;
	LateResult.bUsageKnown = true;
	LateResult.OutputTokens = 1;
	Session->Complete(OldGeneration, LateResult);
	TestTrue(TEXT("A late callback cannot finish the next request"), Session->IsRunning());
	TestEqual(TEXT("A late callback cannot settle its budget"), Session->GetReservedOrSpentTokens(), int64(150));
	Session->Cancel();
	return true;
}
#endif
