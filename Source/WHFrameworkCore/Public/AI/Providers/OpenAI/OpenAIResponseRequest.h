#pragma once

#include "CoreMinimal.h"
#include "AI/AIRequest.h"

class FJsonObject;
struct FWebRequestTransferResult;

// 由调用方会话持有；本类不拥有资产、World 或自动重试队列。
class WHFRAMEWORKCORE_API FOpenAIResponseRequest final : public IAIRequest, public TSharedFromThis<FOpenAIResponseRequest>
{
public:
	FOpenAIResponseRequest();
	virtual ~FOpenAIResponseRequest() override;

	virtual bool BuildRequestPayload(const FAIRequestSettings& InSettings, const FAIRequestInput& InInput, FString& OutPayload, FText& OutError) const override;
	virtual bool Start(const FAIRequestSettings& InSettings, const FAIRequestInput& InInput, TFunction<void(const FAIRequestResult&)> InOnComplete, FText& OutError) override;
	virtual void Cancel() override;
	virtual bool IsRunning() const override;
	const FAIRequestResult& GetLastResult() const;

	// 请求预览和发送复用此序列化；返回值不包含凭据。
	static bool BuildPayload(const FAIRequestSettings& InSettings, const FAIRequestInput& InInput, FString& OutPayload, FText& OutError);
	static bool ParseResponse(const FString& InJson, const FString& InFunctionName, FAIRequestResult& OutResult);

private:
	friend class FOpenAITransportTerminationTest;
	void Complete(FWebRequestTransferResult InResponse);
	static bool ReadUsage(const TSharedPtr<FJsonObject>& InObject, FAIRequestResult& OutResult);
	static bool ReadToken(const TSharedPtr<FJsonObject>& InObject, const FString& InField, int64& OutToken);

	FGuid ActiveRequest;
	FString ExpectedFunction;
	FAIRequestResult LastResult;
	TFunction<void(const FAIRequestResult&)> OnComplete;
};
