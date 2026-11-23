#include "AI/AIManager.h"

#include "AI/Providers/OpenAI/OpenAIResponseRequest.h"
#include "Main/MainManager.h"
#include "Type/NativeTypeIdentity.h"

const FUniqueType FAIManager::Type = FUniqueType(&FManagerBase::Type);
IMPLEMENTATION_MANAGER(FAIManager)

FAIManager::FAIManager() : FManagerBase(Type)
{
}

FAIManager::~FAIManager()
{
}

void FAIManager::OnInitialize()
{
	FManagerBase::OnInitialize();
	RegisterProvider(TEXT("OpenAI"), []() -> TSharedRef<IAIRequest> { return MakeShared<FOpenAIResponseRequest>(); });
}

void FAIManager::OnTermination()
{
	Providers.Reset();
	FManagerBase::OnTermination();
}

bool FAIManager::RegisterProvider(FName InName, TFunction<TSharedRef<IAIRequest>()> InFactory)
{
	if (InName.IsNone() || !InFactory || Providers.Contains(InName)) return false;
	Providers.Add(InName, MoveTemp(InFactory));
	return true;
}

void FAIManager::UnregisterProvider(FName InName)
{
	Providers.Remove(InName);
}

TSharedPtr<IAIRequest> FAIManager::CreateRequest(FName InName) const
{
	const TFunction<TSharedRef<IAIRequest>()>* Factory = Providers.Find(InName);
	if (!Factory) return nullptr;
	return (*Factory)();
}

TArray<FName> FAIManager::GetProviders() const
{
	TArray<FName> Names;
	Providers.GetKeys(Names);
	Names.Sort(FNameLexicalLess());
	return Names;
}
