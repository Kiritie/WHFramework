#include "AI/Generation/AIModelCredential.h"

#include "HAL/PlatformMisc.h"

#if PLATFORM_WINDOWS
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Windows/WindowsHWrapper.h"
#include <dpapi.h>

namespace
{
	FString GetAIModelCredentialPath(const FString& InVariableName)
	{
		return FPaths::ProjectSavedDir() / TEXT("Config/AI") / (FMD5::HashAnsiString(*InVariableName.ToUpper()) + TEXT(".dat"));
	}
}
#endif

FString UE::WHFramework::AI::ResolveModelCredential(const FString& InVariableName)
{
	const FString VariableName = InVariableName.TrimStartAndEnd();
	if (VariableName.IsEmpty() || VariableName.Len() > 128)
	{
		return FString();
	}

	FString Credential = FPlatformMisc::GetEnvironmentVariable(*VariableName).TrimStartAndEnd();
#if PLATFORM_WINDOWS
	TArray<uint8> Encrypted;
	if (Credential.IsEmpty() && FFileHelper::LoadFileToArray(Encrypted, *GetAIModelCredentialPath(VariableName), FILEREAD_Silent) && !Encrypted.IsEmpty())
	{
		DATA_BLOB EncryptedBlob{static_cast<DWORD>(Encrypted.Num()), Encrypted.GetData()};
		DATA_BLOB PlainBlob{};
		if (CryptUnprotectData(&EncryptedBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &PlainBlob))
		{
			const FUTF8ToTCHAR Decoded(reinterpret_cast<const UTF8CHAR*>(PlainBlob.pbData), static_cast<int32>(PlainBlob.cbData));
			Credential = FString(Decoded.Length(), Decoded.Get());
			SecureZeroMemory(PlainBlob.pbData, PlainBlob.cbData);
			LocalFree(PlainBlob.pbData);
		}
	}
#endif
	return Credential;
}

#if WITH_EDITOR
bool UE::WHFramework::AI::SaveLocalModelCredential(const FString& InVariableName, const FString& InCredential)
{
#if PLATFORM_WINDOWS
	const FString VariableName = InVariableName.TrimStartAndEnd();
	if (VariableName.IsEmpty() || VariableName.Len() > 128 || InCredential.IsEmpty() ||
		InCredential.Contains(TEXT("\r")) || InCredential.Contains(TEXT("\n")))
	{
		return false;
	}

	FTCHARToUTF8 Encoded(*InCredential);
	DATA_BLOB PlainBlob{static_cast<DWORD>(Encoded.Length()), const_cast<BYTE*>(reinterpret_cast<const BYTE*>(Encoded.Get()))};
	DATA_BLOB EncryptedBlob{};
	if (!CryptProtectData(&PlainBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &EncryptedBlob))
	{
		return false;
	}

	const FString Path = GetAIModelCredentialPath(VariableName);
	const FString StagingPath = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TArrayView<const uint8> Encrypted(EncryptedBlob.pbData, static_cast<int32>(EncryptedBlob.cbData));
	IFileManager& Files = IFileManager::Get();
	Files.MakeDirectory(*FPaths::GetPath(Path), true);
	const bool bSaved = FFileHelper::SaveArrayToFile(Encrypted, *StagingPath) &&
		Files.Move(*Path, *StagingPath, true);
	Files.Delete(*StagingPath, false, false, true);
	LocalFree(EncryptedBlob.pbData);
	return bSaved;
#else
	return false;
#endif
}
#endif
