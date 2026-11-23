#include "AI/AIRequestBudget.h"
#include "AI/AIManager.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIRequestBudgetTest, "WHFramework.AI.RequestBudget", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIProviderRegistrationTest, "WHFramework.AI.ProviderRegistration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

class FAIProviderTestRequest final : public IAIRequest
{
public:
	virtual bool BuildRequestPayload(const FAIRequestSettings&, const FAIRequestInput&, FString&, FText&) const override { return true; }
	virtual bool Start(const FAIRequestSettings&, const FAIRequestInput&, TFunction<void(const FAIRequestResult&)>, FText&) override { return true; }
	virtual void Cancel() override {}
	virtual bool IsRunning() const override { return false; }
};

bool FAIProviderRegistrationTest::RunTest(const FString& Parameters)
{
	FAIManager* Manager = FAIManager::GetPtr();
	if (!TestNotNull(TEXT("The core AI manager is available"), Manager)) return false;
	const FName Provider(*FString::Printf(TEXT("Test_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TestTrue(TEXT("An independent provider can register"), Manager->RegisterProvider(Provider, []() -> TSharedRef<IAIRequest> { return MakeShared<FAIProviderTestRequest>(); }));
	TestFalse(TEXT("Provider names cannot be silently replaced"), Manager->RegisterProvider(Provider, []() -> TSharedRef<IAIRequest> { return MakeShared<FAIProviderTestRequest>(); }));
	TestTrue(TEXT("The provider creates a generic request"), Manager->CreateRequest(Provider).IsValid());
	Manager->UnregisterProvider(Provider);
	TestFalse(TEXT("Unregistered providers cannot create requests"), Manager->CreateRequest(Provider).IsValid());
	return true;
}

bool FAIRequestBudgetTest::RunTest(const FString& Parameters)
{
	FAIRequestBudget Budget;
	TestTrue(TEXT("A batch within limits can be reserved"), Budget.CanReserve(2, 100, 3, 250));
	Budget.Reserve(100);
	TestFalse(TEXT("A second request cannot overlap the active reservation"), Budget.CanReserve(1, 100, 3, 250));
	Budget.Complete(true, 40);
	TestEqual(TEXT("Known usage replaces the reservation"), Budget.GetReservedOrSpentTokens(), int64(40));
	Budget.Reserve(100);
	Budget.Complete(false, 0);
	TestEqual(TEXT("Unknown usage remains reserved"), Budget.GetReservedOrSpentTokens(), int64(140));
	TestFalse(TEXT("The whole batch must fit the remaining token budget"), Budget.CanReserve(2, 100, 4, 250));
	Budget.Reserve(100);
	Budget.CancelUnsent();
	TestEqual(TEXT("An unsent request refunds its reservation"), Budget.GetReservedOrSpentTokens(), int64(140));
	TestEqual(TEXT("An unsent request does not count toward the request limit"), Budget.GetRequestsSent(), 2);
	return true;
}
#endif
