#include "AI/Providers/OpenAI/OpenAIResponseRequest.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

#if WITH_DEV_AUTOMATION_TESTS
namespace OpenAILocalTransportTest
{
	struct FState
	{
		TArray<TSharedPtr<FOpenAIResponseRequest>> Requests;
		TArray<FAIRequestResult> Results;
		TArray<int32> CompletionCounts;
		double Started = 0;
		bool bCancelled = false;
	};
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FOpenAILocalTransportWait, FAutomationTestBase*, Test, TSharedPtr<OpenAILocalTransportTest::FState>, State);

bool FOpenAILocalTransportWait::Update()
{
	const double Elapsed = FPlatformTime::Seconds() - State->Started;
	if (!State->bCancelled && Elapsed >= 0.5)
	{
		State->bCancelled = true;
		State->Requests[3]->Cancel();
	}
	bool bComplete = State->bCancelled;
	for (int32 Count : State->CompletionCounts)
	{
		bComplete &= Count > 0;
	}
	// Keep the cancelled request alive long enough to catch a late callback.
	if ((!bComplete || Elapsed < 2.5) && Elapsed < 20.0)
	{
		return false;
	}
	Test->TestTrue(TEXT("All requests completed before the deadline"), bComplete);
	if (bComplete)
	{
		Test->TestTrue(TEXT("Successful response is ready"), State->Results[0].Status == EAIRequestStatus::Ready);
		Test->TestEqual(TEXT("Successful response preserves arguments"), State->Results[0].ArgumentsJson, FString(TEXT("{\"ok\":true}")));
		Test->TestEqual(TEXT("HTTP error preserves status"), State->Results[1].HttpStatus, 429);
		Test->TestEqual(TEXT("HTTP error preserves provider code"), State->Results[1].ErrorCode, FString(TEXT("rate_limit")));
		Test->TestEqual(TEXT("HTTP error preserves retry hint"), State->Results[1].RetryAfter, FString(TEXT("7")));
		Test->TestEqual(TEXT("Oversized response is rejected"), State->Results[2].ErrorCode, FString(TEXT("response_limit")));
		Test->TestTrue(TEXT("Cancelled response remains cancelled"), State->Results[3].Status == EAIRequestStatus::Cancelled);
		for (int32 Count : State->CompletionCounts)
		{
			Test->TestEqual(TEXT("Each request completes exactly once"), Count, 1);
		}
	}
	for (const TSharedPtr<FOpenAIResponseRequest>& Request : State->Requests)
	{
		Request->Cancel();
	}
	return true;
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FOpenAILocalTransportTest, "WHFramework.AI.OpenAI.LocalTransport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FOpenAILocalTransportTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	int32 Port = 0;
	if (FParse::Value(FCommandLine::Get(), TEXT("OpenAILocalTestPort="), Port) && Port > 0 && Port <= 65535)
	{
		OutBeautifiedNames.Add(TEXT("HTTPS"));
		OutTestCommands.Add(FString::FromInt(Port));
	}
}

bool FOpenAILocalTransportTest::RunTest(const FString& Parameters)
{
	const TSharedPtr<OpenAILocalTransportTest::FState> State = MakeShared<OpenAILocalTransportTest::FState>();
	State->Results.SetNum(4);
	State->CompletionCounts.Init(0, 4);
	FAIRequestInput Input;
	Input.FunctionName = TEXT("test_function");
	Input.Prompt = TEXT("local transport test");
	Input.ContextJson = TEXT("{}");
	Input.ParametersSchemaJson = TEXT("{\"type\":\"object\",\"properties\":{},\"required\":[],\"additionalProperties\":false}");
	FAIRequestSettings Settings;
	Settings.Model = TEXT("local-test-model");
	Settings.KeyEnvironmentVariable = TEXT("WHFRAMEWORK_LOCAL_TEST_KEY");
	Settings.TimeoutSeconds = 10;
	const TCHAR* Paths[] = {TEXT("success"), TEXT("error"), TEXT("large"), TEXT("slow")};
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Settings.Endpoint = FString::Printf(TEXT("https://127.0.0.1:%s/%s"), *Parameters, Paths[Index]);
		Settings.MaxResponseBytes = Index == 2 ? 128 : 4096;
		const TSharedPtr<FOpenAIResponseRequest> Request = MakeShared<FOpenAIResponseRequest>();
		State->Requests.Add(Request);
		FText Error;
		if (!Request->Start(Settings, Input, [State, Index](const FAIRequestResult& Result)
		{
			State->Results[Index] = Result;
			++State->CompletionCounts[Index];
		}, Error))
		{
			AddError(TEXT("Local request failed to start: ") + Error.ToString());
			for (const TSharedPtr<FOpenAIResponseRequest>& Started : State->Requests) Started->Cancel();
			return false;
		}
	}
	State->Started = FPlatformTime::Seconds();
	ADD_LATENT_AUTOMATION_COMMAND(FOpenAILocalTransportWait(this, State));
	return true;
}
#endif
