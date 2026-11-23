#include "WebRequest/WebRequestManager.h"
#include "AI/Providers/OpenAI/OpenAIResponseRequest.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWebRequestManagerTerminationTest, "WHFramework.WebRequest.TerminationCompletesBoundedRequests", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWebRequestManagerTerminationTest::RunTest(const FString& Parameters)
{
	FWebRequestManager Manager;
	Manager.OnInitialize();
	const FGuid Id = FGuid::NewGuid();
	int32 CompletionCount = 0;
	FWebRequestTransferResult Received;
	Manager.BoundedRequestCompletions.Add(Id, [&CompletionCount, &Received](FWebRequestTransferResult Result)
	{
		++CompletionCount;
		Received = MoveTemp(Result);
	});
	Manager.OnTermination();
	TestEqual(TEXT("Termination delivers one completion"), CompletionCount, 1);
	TestTrue(TEXT("Completion identifies the original request"), Received.RequestId == Id);
	TestTrue(TEXT("Completion identifies transport shutdown"), Received.bManagerTerminated);
	TestFalse(TEXT("Shutdown does not report success"), Received.bSucceeded);
	Manager.OnTermination();
	TestEqual(TEXT("Repeated termination does not complete twice"), CompletionCount, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOpenAITransportTerminationTest, "WHFramework.AI.OpenAI.TransportTermination", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOpenAITransportTerminationTest::RunTest(const FString& Parameters)
{
	const TSharedRef<FOpenAIResponseRequest> Request = MakeShared<FOpenAIResponseRequest>();
	Request->ActiveRequest = FGuid::NewGuid();
	FWebRequestTransferResult Transfer;
	Transfer.RequestId = Request->ActiveRequest;
	Transfer.bManagerTerminated = true;
	int32 CompletionCount = 0;
	FAIRequestResult Received;
	Request->OnComplete = [&CompletionCount, &Received](const FAIRequestResult& Result)
	{
		++CompletionCount;
		Received = Result;
	};
	Request->Complete(Transfer);
	TestEqual(TEXT("Shutdown completes the AI request"), CompletionCount, 1);
	TestFalse(TEXT("The AI request stops running"), Request->IsRunning());
	TestEqual(TEXT("Shutdown produces a transport error"), Received.ErrorCode, FString(TEXT("transport_stopped")));
	TestFalse(TEXT("Shutdown leaves usage unknown"), Received.bUsageKnown);
	Request->Complete(Transfer);
	TestEqual(TEXT("A late transport completion is ignored"), CompletionCount, 1);
	return true;
}
#endif
