// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "InputTypes.h"
#include "Type/NativeTypeIdentity.h"
#include "Main/MainTypes.h"
#include "Main/Base/ManagerBase.h"

class APlayerController;

DECLARE_MULTICAST_DELEGATE_ThreeParams(
	FOnGlobalInputModeChanged,
	APlayerController*,
	EInputMode,
	EInputMode);

class WHFRAMEWORKCORE_API FInputManager : public FManagerBase
{
	GENERATED_MANAGER(FInputManager)

public:	
	FInputManager();

	virtual ~FInputManager() override;
	
	static const FUniqueType Type;

	//////////////////////////////////////////////////////////////////////////
	// ManagerBase
public:
	virtual void OnInitialize() override;

	virtual void OnPreparatory() override;

	virtual void OnReset() override;

	virtual void OnRefresh(float DeltaSeconds) override;

	virtual void OnTermination() override;

	//////////////////////////////////////////////////////////////////////////
	// InputManager
public:
	virtual void UpdateInputMode();

	virtual void RequestInputMode(const void* InOwner, EInputMode InInputMode, int32 InPriority = 0, bool bInYieldToCommonUI = false);

	virtual void ReleaseInputMode(const void* InOwner);

	void SetPlayerInputMode(APlayerController* InController, EInputMode InDefaultInputMode, TOptional<EInputMode> InCommonUIInputMode);

	void ReleasePlayerInputMode(APlayerController* InController);

protected:
	struct FInputModeRequest
	{
		EInputMode InputMode = EInputMode::None;
		int32 Priority = 0;
		bool bYieldToCommonUI = false;
	};

	EInputMode DefaultInputMode;
	
	struct FPlayerInputMode
	{
		EInputMode DefaultMode = EInputMode::GameOnly;
		EInputMode ResolvedMode = EInputMode::None;
		TOptional<EInputMode> CommonUIMode;
	};

	TMap<TWeakObjectPtr<APlayerController>, FPlayerInputMode> PlayerInputModes;

	TMap<const void*, FInputModeRequest> InputModeRequests;

public:
	FOnGlobalInputModeChanged OnInputModeChanged;
	
public:
	virtual EInputMode GetDefaultInputMode() const { return DefaultInputMode; }

	virtual void SetDefaultInputMode(EInputMode InInputMode);

	virtual EInputMode GetGlobalInputMode(APlayerController* InController) const;
};
