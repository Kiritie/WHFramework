// Fill out your copyright notice in the Description page of Project Settings.

#include "WebRequest/WebRequestManager.h"
#include "Type/NativeTypeIdentity.h"

#include "HttpModule.h"
#include "Debug/DebugTypes.h"
#include "Interfaces/IHttpResponse.h"
#include "Main/MainManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "WebRequest/FileDownloader/FileDownloaderInterface.h"
#include "Misc/ScopeLock.h"
#include "Serialization/Archive.h"

class FWebRequestManager::FResponseBuffer : public FArchive
{
public:
	explicit FResponseBuffer(int32 InLimit) : Limit(InLimit)
	{
		SetIsSaving(true);
	}

	virtual void Serialize(void* Data, int64 Length) override
	{
		FScopeLock Lock(&Mutex);
		if (bTooLarge)
		{
			return;
		}
		if (Length < 0 || Length > Limit - Bytes.Num())
		{
			bTooLarge = true;
			SetError();
			return;
		}
		if (Length > 0)
		{
			Bytes.Append(static_cast<const uint8*>(Data), static_cast<int32>(Length));
		}
	}

	void Take(FWebRequestTransferResult& OutResult)
	{
		FScopeLock Lock(&Mutex);
		OutResult.bResponseTooLarge = bTooLarge;
		OutResult.Body = MoveTemp(Bytes);
	}

private:
	FCriticalSection Mutex;
	int32 Limit;
	TArray<uint8> Bytes;
	bool bTooLarge = false;
};

const FUniqueType FWebRequestManager::Type = FUniqueType(&FManagerBase::Type);

IMPLEMENTATION_MANAGER(FWebRequestManager)

// Sets default values
FWebRequestManager::FWebRequestManager() : FManagerBase(Type)
{
	bLocalMode = false;
	ServerIP = TEXT("");
	ServerPort = 0;
	bConnected = false;
	Downloaders = TArray<TSharedPtr<IFileDownloaderInterface>>();
}

FWebRequestManager::~FWebRequestManager()
{
	OnTermination();
}

void FWebRequestManager::OnInitialize()
{
	FManagerBase::OnInitialize();
	bStopping = false;
	Lifetime = MakeShared<uint8>(0);
}

void FWebRequestManager::OnPreparatory()
{
	FManagerBase::OnPreparatory();

	ConnectServer();
}

void FWebRequestManager::OnRefresh(float DeltaSeconds)
{
	FManagerBase::OnRefresh(DeltaSeconds);

	for(auto& Iter : TArray(Downloaders))
	{
		Iter->RefreshDownload(DeltaSeconds);
	}
}

void FWebRequestManager::OnTermination()
{
    check(IsInGameThread());
    if (bStopping) return;
    bStopping = true;
    Lifetime.Reset();
    ConnectRequestId.Invalidate();
    auto Requests = MoveTemp(WebRequestMap);
    WebRequestMap.Reset();
    auto Completions = MoveTemp(BoundedRequestCompletions);
    BoundedRequestCompletions.Reset();
    for (auto& Entry : Requests)
    {
        if (Entry.Value)
        {
            Entry.Value->OnProcessRequestComplete().Unbind();
            Entry.Value->CancelRequest();
        }
    }
    const auto ActiveDownloaders = MoveTemp(Downloaders);
    Downloaders.Reset();
    for (const auto& Downloader : ActiveDownloaders)
    {
        if (!Downloader) continue;
        Downloader->OnProgress.Clear();
        Downloader->OnComplete.Clear();
        Downloader->OnDestroy.Clear();
        Downloader->bAutoDestroy = false;
        Downloader->CancelDownload();
    }
    for (auto& Entry : Completions)
    {
        if (!Entry.Value) continue;
        FWebRequestTransferResult Result;
        Result.RequestId = Entry.Key;
        Result.bManagerTerminated = true;
        Entry.Value(MoveTemp(Result));
    }
    bConnected = false;
    FManagerBase::OnTermination();
}

void FWebRequestManager::ConnectServer()
{
	if (ConnectRequestId.IsValid()) CancelWebRequest(ConnectRequestId);
	
	ConnectRequestId = SendWebRequest(GetServerURL(), EWebRequestMethod::Get, {}, {}, [this](FHttpRequestPtr Request, FHttpResponsePtr Response, bool bSuccess)
	{
		bConnected = bSuccess;
	});
}

FGuid FWebRequestManager::SendWebRequest(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, FWebContent InContent, TFunction<void(FHttpRequestPtr, FHttpResponsePtr, bool)> OnComplete, FGuid InRequestId)
{
	check(IsInGameThread());
	if (bStopping || !Lifetime) return FGuid();
	const FGuid RequestId = InRequestId.IsValid() ? InRequestId : FGuid::NewGuid();
	if (WebRequestMap.Contains(RequestId)) return FGuid();
	const TSharedRef<IHttpRequest, ESPMode::ThreadSafe> HttpRequest = FHttpModule::Get().CreateRequest();
	HttpRequest->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnGameThread);

	HttpRequest->SetURL((InUrl.StartsWith(TEXT("/")) ? (GetServerURL() + InUrl) : InUrl) + (InContent.ContentType == EWebContentType::Form_Url ? (TEXT("?") + InContent.ToString()) : TEXT("")));

	WebRequestMap.Emplace(RequestId, HttpRequest.ToSharedPtr());

	FString ContentType;
	switch(InContent.ContentType)
	{
		case EWebContentType::Form_Url:
		case EWebContentType::Form_Body:
		{
			ContentType = TEXT("application/x-www-form-urlencoded; charset=utf-8");
			break;
		}
		case EWebContentType::Text:
		{
			ContentType = TEXT("text/plain; charset=utf-8");
			break;
		}
		case EWebContentType::Json:
		{
			ContentType = TEXT("application/json; charset=utf-8");
			break;
		}
		case EWebContentType::Data:
		{
			ContentType = TEXT("multipart/form-data; charset=utf-8; boundary =---------------------------" + FString::FromInt(FDateTime::Now().GetTicks()));
			break;
		}
	}
	InHeadMap.Add(TEXT("Content-Type"), ContentType);
	InHeadMap.Add(TEXT("timestamp"), FString::FromInt(FDateTime::UtcNow().ToUnixTimestamp()));

	for(auto& Iter : InHeadMap.GetSource())
	{
		HttpRequest->SetHeader(Iter.Key, Iter.Value);
	}

	if(InContent.ContentType != EWebContentType::Form_Url)
	{
		HttpRequest->SetContentAsString(InContent.ToString());
	}

	switch(InMethod)
	{
		case EWebRequestMethod::Get:
		{
			HttpRequest->SetVerb("GET");
			break;
		}
		case EWebRequestMethod::Post:
		{
			HttpRequest->SetVerb("POST");
			break;
		}
	}

	const TWeakPtr<uint8> WeakLifetime = Lifetime;
	HttpRequest->OnProcessRequestComplete().BindLambda([this, WeakLifetime, RequestId, OnComplete](FHttpRequestPtr Request, FHttpResponsePtr Response, bool bSucceeded)
	{
		if (WeakLifetime.IsValid()) OnWebRequestComplete(RequestId, Request, Response, bSucceeded, OnComplete);
	});

	WHLog(TEXT("Start send web request"), EDC_WebRequest);
	WHLog(FString::Printf(TEXT("------> Method: %s"), *HttpRequest->GetVerb()), EDC_WebRequest);

	if (!HttpRequest->ProcessRequest())
	{
		WebRequestMap.Remove(RequestId);
		HttpRequest->OnProcessRequestComplete().Unbind();
		return FGuid();
	}
	return RequestId;
}

FGuid FWebRequestManager::SendWebRequest(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, FWebContent InContent, FOnWebRequestComplete_WithText OnComplete)
{
	return SendWebRequest(InUrl, InMethod, InHeadMap, InContent, [OnComplete](FHttpRequestPtr Request, FHttpResponsePtr Response, bool bSuccess)
	{
		OnComplete.ExecuteIfBound(bSuccess && Response.IsValid() ? Response->GetContentAsString() : TEXT(""));
	});
}

FGuid FWebRequestManager::SendWebRequest(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, FWebContent InContent, FOnWebRequestComplete_WithJson OnComplete)
{
	return SendWebRequest(InUrl, InMethod, InHeadMap, InContent, [OnComplete](FHttpRequestPtr Request, FHttpResponsePtr Response, bool bSuccess)
	{
		TSharedPtr<FJsonObject> Json;
		if(bSuccess && Response.IsValid())
		{
			const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(Response->GetContentAsString());
			FJsonSerializer::Deserialize(JsonReader, Json);
		}
		OnComplete.ExecuteIfBound(Json);
	});
}

FGuid FWebRequestManager::SendWebRequestWithOptions(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, const FString& InBody, const FWebRequestOptions& InOptions, TFunction<void(FWebRequestTransferResult)> OnComplete, FGuid InRequestId)
{
	if (!IsInGameThread() || bStopping || !Lifetime || !OnComplete)
	{
		return FGuid();
	}
	if (!FMath::IsFinite(InOptions.TimeoutSeconds) || InOptions.TimeoutSeconds <= 0.0f || InOptions.MaxRequestBytes <= 0 || InOptions.MaxResponseBytes <= 0)
	{
		return FGuid();
	}
	const FTCHARToUTF8 EncodedBody(*InBody);
	if (EncodedBody.Length() > InOptions.MaxRequestBytes || (!InUrl.StartsWith(TEXT("https://")) && !InUrl.StartsWith(TEXT("http://"))))
	{
		return FGuid();
	}
	if (InMethod != EWebRequestMethod::Get && InMethod != EWebRequestMethod::Post)
	{
		return FGuid();
	}
	const FGuid RequestId = InRequestId.IsValid() ? InRequestId : FGuid::NewGuid();
	if (WebRequestMap.Contains(RequestId))
	{
		return FGuid();
	}

	const TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
	const TSharedRef<FResponseBuffer> Buffer = MakeShared<FResponseBuffer>(InOptions.MaxResponseBytes);
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnGameThread);
	Request->SetURL(InUrl);
	Request->SetVerb(InMethod == EWebRequestMethod::Post ? TEXT("POST") : TEXT("GET"));
	Request->SetTimeout(InOptions.TimeoutSeconds);
	Request->SetActivityTimeout(InOptions.TimeoutSeconds);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json; charset=utf-8"));
	for (const auto& Header : InHeadMap.GetSource())
	{
		Request->SetHeader(Header.Key, Header.Value);
	}
	Request->SetContentAsString(InBody);
	if (!Request->SetResponseBodyReceiveStream(Buffer))
	{
		return FGuid();
	}

	const TWeakPtr<uint8> WeakLifetime = Lifetime;
	Request->OnProcessRequestComplete().BindLambda([this, WeakLifetime, RequestId, Buffer](FHttpRequestPtr CompletedRequest, FHttpResponsePtr Response, bool bSucceeded) mutable
	{
		// 收取流只持有自己的缓冲区；回调仅在 Manager 及原请求仍有效时接线。
		if (!WeakLifetime.IsValid())
		{
			return;
		}
		const TSharedPtr<IHttpRequest>* OwnedRequest = WebRequestMap.Find(RequestId);
		if (bStopping || !OwnedRequest || *OwnedRequest != CompletedRequest)
		{
			return;
		}
		WebRequestMap.Remove(RequestId);
		TFunction<void(FWebRequestTransferResult)> Completion;
		if (!BoundedRequestCompletions.RemoveAndCopyValue(RequestId, Completion)) return;
		FWebRequestTransferResult Result;
		Result.RequestId = RequestId;
		Buffer->Take(Result);
		Result.bTimedOut = CompletedRequest->GetFailureReason() == EHttpFailureReason::TimedOut;
		if (Response.IsValid())
		{
			Result.StatusCode = Response->GetResponseCode();
			Result.ServerRequestId = Response->GetHeader(TEXT("x-request-id")).Left(256);
			Result.RetryAfter = Response->GetHeader(TEXT("Retry-After")).Left(256);
		}
		Result.bSucceeded = bSucceeded && !Result.bResponseTooLarge && Result.StatusCode >= 200 && Result.StatusCode < 300;
		if (Completion) Completion(MoveTemp(Result));
	});
	WebRequestMap.Add(RequestId, Request);
	BoundedRequestCompletions.Add(RequestId, MoveTemp(OnComplete));
	if (!Request->ProcessRequest())
	{
		WebRequestMap.Remove(RequestId);
		BoundedRequestCompletions.Remove(RequestId);
		Request->OnProcessRequestComplete().Unbind();
		return FGuid();
	}
	return RequestId;
}

bool FWebRequestManager::CancelWebRequest(const FGuid& RequestId)
{
    check(IsInGameThread());
    TSharedPtr<IHttpRequest> Request;
    if (!WebRequestMap.RemoveAndCopyValue(RequestId, Request)) return false;
    BoundedRequestCompletions.Remove(RequestId);
    if (Request)
    {
        Request->OnProcessRequestComplete().Unbind();
        Request->CancelRequest();
    }
    return true;
}

TSharedPtr<IHttpRequest> FWebRequestManager::GetWebRequest(const FGuid& RequestId) const
{
    check(IsInGameThread());
    const TSharedPtr<IHttpRequest>* Found = WebRequestMap.Find(RequestId);
    return Found ? *Found : nullptr;
}

void FWebRequestManager::AddDownloader(const TSharedPtr<IFileDownloaderInterface>& Downloader)
{
	if(!Downloader) return;
	
	if(!Downloaders.Contains(Downloader))
	{
		Downloaders.Add(Downloader);
	}
}

void FWebRequestManager::RemoveDownloader(const TSharedPtr<IFileDownloaderInterface>& Downloader)
{
	if(!Downloader) return;;

	if(Downloaders.Contains(Downloader))
	{
		Downloaders.Remove(Downloader);
	}
}

void FWebRequestManager::OnWebRequestComplete(FGuid RequestId, FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded, TFunction<void(FHttpRequestPtr, FHttpResponsePtr, bool)> OnComplete)
{
	check(IsInGameThread());
	TSharedPtr<IHttpRequest>* Found = WebRequestMap.Find(RequestId);
	if (bStopping || !HttpRequest.IsValid() || !Found || *Found != HttpRequest) return;
	WebRequestMap.Remove(RequestId);

	if(!HttpResponse.IsValid())
	{
		WHLog(FString::Printf(TEXT("Unable to process web request: %s"), *HttpRequest->GetURL()), EDC_WebRequest, EDV_Warning);
		OnComplete(HttpRequest, HttpResponse, false);
		return;
	}

	if(HttpRequest.IsValid())
	{
		FString Timestamp = HttpRequest->GetHeader("timestamp");
		if(!Timestamp.IsEmpty())
		{
			const int64 RequestTime = FCString::Atoi64(*Timestamp);
			const int64 Now = FDateTime::UtcNow().ToUnixTimestamp();
			const int64 SpendTime = Now - RequestTime;
			if(SpendTime > 8000)
			{
				WHLog(FString::Printf(TEXT("Web request spendtime to long: %d"), (int)SpendTime), EDC_WebRequest, EDV_Warning);
				WHLog(FString::Printf(TEXT("------> URL: %s"), *HttpRequest->GetURL()), EDC_WebRequest, EDV_Warning);
			}
		}
	}

	if(bSucceeded && EHttpResponseCodes::IsOk(HttpResponse->GetResponseCode()))
	{
		WHLog(TEXT("Web request successed"), EDC_WebRequest);
		WHLog(FString::Printf(TEXT("------> URL: %s"), *HttpRequest->GetURL()), EDC_WebRequest);
		WHLog(FString::Printf(TEXT("------> Message body: %s"), *HttpResponse->GetContentAsString()), EDC_WebRequest);
		OnComplete(HttpRequest, HttpResponse, true);
	}
	else
	{
		WHLog(FString::Printf(TEXT("Web response returned error code: %d"), HttpResponse->GetResponseCode()), EDC_WebRequest, EDV_Error);
		WHLog(FString::Printf(TEXT("------> URL: %s"), *HttpRequest->GetURL()), EDC_WebRequest, EDV_Error);
		WHLog(FString::Printf(TEXT("------> Message body: %s"), *HttpResponse->GetContentAsString()), EDC_WebRequest, EDV_Error);
		OnComplete(HttpRequest, HttpResponse, false);
	}
}

FString FWebRequestManager::GetServerURL() const
{
	return FString::Printf(TEXT("%s:%d"), *ServerIP, ServerPort);
}

void FWebRequestManager::SetServerURL(const FString& InServerURL)
{
	const int32 MidIndex = InServerURL.Find(TEXT(":"), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
	ServerIP = InServerURL.Mid(0, MidIndex);
	ServerPort = FCString::Atoi(*InServerURL.Mid(MidIndex + 1));
}

