#pragma once

#include "CoreMinimal.h"

enum class EAIRequestStatus : uint8
{
	None = 0,
	Requesting,
	Ready,
	Refused,
	Incomplete,
	Failed,
	Cancelled
};

struct WHFRAMEWORKCORE_API FAIRequestSettings
{
	FString Endpoint;
	FString Model;
	FString KeyEnvironmentVariable;
	float TimeoutSeconds = 180.0f;
	int32 MaxInputBytes = 2 * 1024 * 1024;
	int32 MaxResponseBytes = 4 * 1024 * 1024;
	int32 MaxOutputTokens = 16384;
};

struct WHFRAMEWORKCORE_API FAIRequestImage
{
	FString DisplayName;
	FString MimeType;
	TArray<uint8> Bytes;
};

struct WHFRAMEWORKCORE_API FAIRequestInput
{
	FString Instructions;
	FString Prompt;
	FString ContextJson;
	FString FunctionName;
	FString FunctionDescription;
	FString ParametersSchemaJson;
	TArray<FAIRequestImage> Images;
};

struct WHFRAMEWORKCORE_API FAIRequestResult
{
	FGuid RequestId;
	EAIRequestStatus Status = EAIRequestStatus::None;
	FString ResponseId;
	FString ServerRequestId;
	FString Model;
	FString FunctionName;
	FString ArgumentsJson;
	FString ErrorCode;
	FString RetryAfter;
	FText Message;
	int32 HttpStatus = 0;
	int64 InputTokens = -1;
	int64 OutputTokens = -1;
	int64 TotalTokens = -1;
	bool bUsageKnown = false;
};

class WHFRAMEWORKCORE_API IAIRequest
{
public:
	virtual ~IAIRequest() = default;
	virtual bool BuildRequestPayload(const FAIRequestSettings& InSettings, const FAIRequestInput& InInput, FString& OutPayload, FText& OutError) const = 0;
	virtual bool Start(const FAIRequestSettings& InSettings, const FAIRequestInput& InInput, TFunction<void(const FAIRequestResult&)> InOnComplete, FText& OutError) = 0;
	virtual void Cancel() = 0;
	virtual bool IsRunning() const = 0;
};

