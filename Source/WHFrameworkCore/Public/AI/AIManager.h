#pragma once

#include "AI/AIRequest.h"
#include "Main/Base/ManagerBase.h"
#include "Main/MainTypes.h"

class WHFRAMEWORKCORE_API FAIManager : public FManagerBase
{
	GENERATED_MANAGER(FAIManager)

public:
	FAIManager();
	virtual ~FAIManager() override;
	static const FUniqueType Type;

	virtual void OnInitialize() override;
	virtual void OnTermination() override;

	bool RegisterProvider(FName InName, TFunction<TSharedRef<IAIRequest>()> InFactory);
	void UnregisterProvider(FName InName);
	TSharedPtr<IAIRequest> CreateRequest(FName InName) const;
	TArray<FName> GetProviders() const;

private:
	TMap<FName, TFunction<TSharedRef<IAIRequest>()>> Providers;
};
