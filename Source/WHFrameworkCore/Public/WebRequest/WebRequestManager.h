// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "WebRequestTypes.h"
#include "Type/NativeTypeIdentity.h"
#include "Interfaces/IHttpRequest.h"
#include "Main/MainTypes.h"
#include "Main/Base/ManagerBase.h"

class IFileDownloaderInterface;
class FFileDownloaderCollection;
class FFileDownloader;

class WHFRAMEWORKCORE_API FWebRequestManager : public FManagerBase
{
	GENERATED_MANAGER(FWebRequestManager)

private:
	friend class FWebRequestManagerTerminationTest;
	class FResponseBuffer;

public:	
	// ParamSets default values for this actor's properties
	FWebRequestManager();

	virtual ~FWebRequestManager() override;
	
	static const FUniqueType Type;

public:
	virtual void OnInitialize() override;
	
	virtual void OnPreparatory() override;

	virtual void OnRefresh(float DeltaSeconds) override;

	virtual void OnTermination() override;

public:
	virtual void ConnectServer(); 

public:
	virtual FGuid SendWebRequest(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, FWebContent InContent, TFunction<void(FHttpRequestPtr, FHttpResponsePtr, bool)> OnComplete, FGuid InRequestId = FGuid());

	virtual FGuid SendWebRequest(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, FWebContent InContent, FOnWebRequestComplete_WithText OnComplete);

	virtual FGuid SendWebRequest(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, FWebContent InContent, FOnWebRequestComplete_WithJson OnComplete);

	// 需要有界响应和独立超时的调用使用此入口；不记录请求头或正文。
	FGuid SendWebRequestWithOptions(const FString& InUrl, EWebRequestMethod InMethod, FParameterMap InHeadMap, const FString& InBody, const FWebRequestOptions& InOptions, TFunction<void(FWebRequestTransferResult)> OnComplete, FGuid InRequestId = FGuid());

	virtual bool CancelWebRequest(const FGuid& RequestId);

	virtual TSharedPtr<IHttpRequest> GetWebRequest(const FGuid& RequestId) const;

public:
	virtual void AddDownloader(const TSharedPtr<IFileDownloaderInterface>& Downloader);

	virtual void RemoveDownloader(const TSharedPtr<IFileDownloaderInterface>& Downloader);

protected:
	virtual void OnWebRequestComplete(FGuid RequestId, FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded, TFunction<void(FHttpRequestPtr, FHttpResponsePtr, bool)> OnComplete);

protected:
	bool bLocalMode;

	FString ServerIP;

	int32 ServerPort;

	bool bConnected;

	TMap<FGuid, TSharedPtr<IHttpRequest>> WebRequestMap;
	TMap<FGuid, TFunction<void(FWebRequestTransferResult)>> BoundedRequestCompletions;
	TSharedPtr<uint8> Lifetime;
	FGuid ConnectRequestId;
	bool bStopping = false;

	TArray<TSharedPtr<IFileDownloaderInterface>> Downloaders;

public:
	bool IsLocalMode() const { return bLocalMode; }

	void SetLocalMode(bool bInLocalMode) { this->bLocalMode = bInLocalMode; }

	FString GetServerIP() const { return ServerIP; }
	
	void SetServerIP(const FString& InServerIP) { ServerIP = InServerIP; }

	int32 GetServerPort() const { return ServerPort; }

	void SetServerPort(int32 InServerPort) { ServerPort = InServerPort; }

	FString GetServerURL() const;
	
	void SetServerURL(const FString& InServerURL);

	bool IsConnected() const { return bConnected; }

	TArray<TSharedPtr<IFileDownloaderInterface>> GetAllDownloader() { return Downloaders; }
	
	template<class T>
	TArray<TSharedPtr<T>> GetAllDownloader()
	{
		TArray<TSharedPtr<T>> ReturnValues;
		for(auto& Iter : TArray(Downloaders))
		{
			if(Iter && Iter->IsA<T>())
			{
				ReturnValues.Add(StaticCastSharedPtr<T>(Iter));
			}
		}
		return ReturnValues;
	}
};

