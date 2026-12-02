#include "Voxel/Task/VoxelTerrainWorkerProcess.h"

#include "Async/Async.h"
#include "Features/IModularFeatures.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "IPAddress.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/QueuedThreadPool.h"
#include "Misc/ScopeExit.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

namespace
{
	constexpr int32 PacketLimit = 64 * 1024 * 1024;
	constexpr uint32 ProtocolVersion = 1;

	struct FWorkerSession
	{
		FGuid Token;
		FString ReadyFile;
		FProcHandle Process;
		uint32 Pid = 0;
		TAtomic<int32> Port{0};
		struct FOperationTotals
		{
			uint64 Replies = 0;
			uint64 InputBytes = 0;
			uint64 OutputBytes = 0;
		};
		FCriticalSection TotalsMutex;
		TMap<FName, FOperationTotals> Totals;
		TAtomic<bool> Closed{false};
		~FWorkerSession() { if (Process.IsValid()) FPlatformProcess::CloseProc(Process); }
	};

	FCriticalSection SessionMutex;
	TSharedPtr<FWorkerSession, ESPMode::ThreadSafe> Session;

	FString ReadyPath(const FGuid& Token)
	{
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir() / TEXT("TerrainWorker") / Token.ToString());
	}

	ISocketSubsystem* Sockets() { return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM); }

	TSharedRef<FInternetAddr> Loopback(int32 Port)
	{
		auto Address = Sockets()->CreateInternetAddr();
		bool bValid = false;
		Address->SetIp(TEXT("127.0.0.1"), bValid);
		check(bValid);
		Address->SetPort(Port);
		return Address;
	}

	bool Transfer(FSocket& Socket, uint8* Data, int32 Size, bool bSend, TFunctionRef<bool()> Stopped)
	{
		const double End = FPlatformTime::Seconds() + 90.0;
		while (Size > 0 && !Stopped() && FPlatformTime::Seconds() < End)
		{
			if (!Socket.Wait(bSend ? ESocketWaitConditions::WaitForWrite : ESocketWaitConditions::WaitForRead,
				FTimespan::FromMilliseconds(25))) continue;
			int32 Count = 0;
			if (!(bSend ? Socket.Send(Data, Size, Count) : Socket.Recv(Data, Size, Count)))
			{
				if (bSend && Sockets()->GetLastErrorCode() == SE_EWOULDBLOCK) continue;
				return false;
			}
			if (!Count) continue;
			Data += Count;
			Size -= Count;
		}
		return Size == 0 && !Stopped();
	}

	struct FRequestHeader
	{
		FGuid Token;
		uint32 Version;
		int32 NameSize;
		int32 BodySize;
	};

	struct FReplyHeader { int32 Status; int32 Size; };

	struct FWorkerJob
	{
		FSocket* Socket = nullptr;
		TAtomic<bool> Computing{false};
		TAtomic<bool> Canceled{false};
		TFuture<void> Future;
		~FWorkerJob() { if (Socket) Sockets()->DestroySocket(Socket); }
	};

	void ServeRequest(FWorkerJob& Job, const FGuid Token)
	{
		FSocket& Socket = *Job.Socket;
		const auto Stopped = [&] { return Job.Canceled.Load(); };
		FRequestHeader Header{};
		if (!Transfer(Socket, reinterpret_cast<uint8*>(&Header), sizeof(Header), false, Stopped) ||
			Header.Token != Token || Header.Version != ProtocolVersion || Header.NameSize < 1 ||
			Header.NameSize > 128 || Header.BodySize < 0 || Header.BodySize > PacketLimit) return;
		ANSICHAR Name[129]{};
		if (!Transfer(Socket, reinterpret_cast<uint8*>(Name), Header.NameSize, false, Stopped)) return;
		TArray<uint8> Input;
		Input.SetNumUninitialized(Header.BodySize);
		if (!Transfer(Socket, Input.GetData(), Input.Num(), false, Stopped)) return;
		TArray<uint8> Output;
		FString Error;
		IVoxelTerrainWorkerOperation* Operation = nullptr;
		{
			IModularFeatures::FScopedLockModularFeatureList Lock;
			for (auto* Candidate : IModularFeatures::Get().GetModularFeatureImplementations<IVoxelTerrainWorkerOperation>(
				IVoxelTerrainWorkerOperation::FeatureName()))
				if (Candidate->OperationName() == FName(ANSI_TO_TCHAR(Name))) { Operation = Candidate; break; }
		}
		Job.Computing.Store(true);
		bool bOk = Operation && Operation->Execute(Input, Output, Error, &Job.Canceled);
		Job.Computing.Store(false);
		if (Output.Num() > PacketLimit) { bOk = false; Error = TEXT("Terrain worker response exceeds packet limit"); }
		if (!bOk)
		{
			if (Error.IsEmpty()) Error = TEXT("Unknown terrain worker operation");
			FTCHARToUTF8 Message(*Error);
			Output.Reset();
			Output.Append(reinterpret_cast<const uint8*>(Message.Get()), FMath::Min(Message.Length(), PacketLimit));
		}
		FReplyHeader Reply{bOk ? 0 : 1, Output.Num()};
		if (Transfer(Socket, reinterpret_cast<uint8*>(&Reply), sizeof(Reply), true, Stopped))
			Transfer(Socket, Output.GetData(), Output.Num(), true, Stopped);
	}
}

FName IVoxelTerrainWorkerOperation::FeatureName() { static const FName Name(TEXT("VoxelTerrainWorkerOperation")); return Name; }

void FVoxelTerrainWorkerProcess::Start()
{
	check(IsInGameThread());
	FScopeLock Lock(&SessionMutex);
	if (Session || IsRunningCommandlet()) return;
	Session = MakeShared<FWorkerSession, ESPMode::ThreadSafe>();
	Session->Token = FGuid::NewGuid();
	Session->ReadyFile = ReadyPath(Session->Token);
	const FString Exe = FPlatformProcess::GenerateApplicationPath(TEXT("UnrealEditor-Cmd"), EBuildConfiguration::Development);
	const FString Args = FString::Printf(TEXT("\"%s\" -run=VoxelTerrainWorker -ParentPid=%u -Session=%s -nullrhi -unattended -nosound -nop4 -NoLiveCoding -NoSplash -NoLogTimes -abslog=\"%s\""),
		*FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()), FPlatformProcess::GetCurrentProcessId(), *Session->Token.ToString(),
		*FPaths::ConvertRelativePathToFull(FPaths::ProjectLogDir() / TEXT("VoxelIndependentWorker.log")));
	Session->Process = FPlatformProcess::CreateProc(*Exe, *Args, false, true, true, &Session->Pid, 0, nullptr, nullptr);
	UE_LOG(LogTemp, Display, TEXT("Voxel Independent Worker launched pid=%u valid=%d"), Session->Pid, Session->Process.IsValid());
}

void FVoxelTerrainWorkerProcess::Stop()
{
	TSharedPtr<FWorkerSession, ESPMode::ThreadSafe> Retired;
	{ FScopeLock Lock(&SessionMutex); Retired = MoveTemp(Session); }
	if (!Retired) return;
	Retired->Closed.Store(true);
	{
		FScopeLock Lock(&Retired->TotalsMutex);
		for (const auto& Pair : Retired->Totals)
			UE_LOG(LogTemp, Display, TEXT("Voxel Independent Worker totals: pid=%u operation=%s replies=%llu inputBytes=%llu outputBytes=%llu"),
				Retired->Pid, *Pair.Key.ToString(), Pair.Value.Replies, Pair.Value.InputBytes, Pair.Value.OutputBytes);
	}
	if (Retired->Process.IsValid() && FPlatformProcess::IsProcRunning(Retired->Process))
		FPlatformProcess::TerminateProc(Retired->Process);
	IFileManager::Get().Delete(*Retired->ReadyFile, false, true, true);
}

bool FVoxelTerrainWorkerProcess::IsConfigured()
{
	FScopeLock Lock(&SessionMutex);
	return Session.IsValid();
}

bool FVoxelTerrainWorkerProcess::Request(FName Operation, TConstArrayView<uint8> Input, TArray<uint8>& Output,
	FString& Error, const TAtomic<bool>* Cancel)
{
	TSharedPtr<FWorkerSession, ESPMode::ThreadSafe> Current;
	{ FScopeLock Lock(&SessionMutex); Current = Session; }
	if (!Current || !Current->Process.IsValid() || Input.Num() > PacketLimit || IsInGameThread())
	{ Error = TEXT("InvalidResource: terrain worker request"); return false; }
	const auto Stopped = [&] { return Current->Closed.Load() || (Cancel && Cancel->Load()); };
	const double End = FPlatformTime::Seconds() + 90.0;
	while (!Current->Port.Load() && !Stopped() && FPlatformTime::Seconds() < End)
	{
		if (!FPlatformProcess::IsProcRunning(Current->Process)) break;
		FString Port;
		if (FFileHelper::LoadFileToString(Port, *Current->ReadyFile, FFileHelper::EHashOptions::None, FILEREAD_Silent))
			Current->Port.Store(FCString::Atoi(*Port));
		if (!Current->Port.Load()) FPlatformProcess::SleepNoStats(0.025f);
	}
	if (Stopped()) { Error = TEXT("Canceled"); return false; }
	if (Current->Port.Load() <= 0) { Error = TEXT("Terrain worker did not start"); return false; }
	FSocket* Socket = Sockets()->CreateSocket(NAME_Stream, TEXT("TerrainWorkerClient"), FNetworkProtocolTypes::IPv4);
	if (!Socket) { Error = TEXT("Terrain worker socket unavailable"); return false; }
	ON_SCOPE_EXIT { Sockets()->DestroySocket(Socket); };
	Socket->SetNoDelay(true);
	FTCHARToUTF8 Name(*Operation.ToString());
	FRequestHeader Header{Current->Token, ProtocolVersion, Name.Length(), Input.Num()};
	FReplyHeader Reply{};
	if (!Socket->Connect(*Loopback(Current->Port.Load())) || !Socket->SetNonBlocking(true) ||
		!Transfer(*Socket, reinterpret_cast<uint8*>(&Header), sizeof(Header), true, Stopped) ||
		!Transfer(*Socket, reinterpret_cast<uint8*>(const_cast<ANSICHAR*>(Name.Get())), Name.Length(), true, Stopped) ||
		!Transfer(*Socket, const_cast<uint8*>(Input.GetData()), Input.Num(), true, Stopped) ||
		!Transfer(*Socket, reinterpret_cast<uint8*>(&Reply), sizeof(Reply), false, Stopped) ||
		Reply.Size < 0 || Reply.Size > PacketLimit)
	{ Error = Stopped() ? TEXT("Canceled") : TEXT("Terrain worker connection failed"); return false; }
	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(Reply.Size);
	if (!Transfer(*Socket, Bytes.GetData(), Bytes.Num(), false, Stopped))
	{ Error = Stopped() ? TEXT("Canceled") : TEXT("Terrain worker response interrupted"); return false; }
	if (Reply.Status) { Bytes.Add(0); Error = UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Bytes.GetData())); return false; }
	uint64 Count = 0;
	{
		FScopeLock Lock(&Current->TotalsMutex);
		if (Current->Closed.Load()) { Error = TEXT("Canceled"); return false; }
		auto& Totals = Current->Totals.FindOrAdd(Operation);
		Count = ++Totals.Replies;
		Totals.InputBytes += Input.Num();
		Totals.OutputBytes += Bytes.Num();
	}
	if ((Count & (Count - 1)) == 0)
		UE_LOG(LogTemp, Display, TEXT("Voxel Independent Worker reply: operation=%s completed=%llu pid=%u inputBytes=%d outputBytes=%d"),
			*Operation.ToString(), Count, Current->Pid, Input.Num(), Bytes.Num());
	Output = MoveTemp(Bytes);
	return true;
}

int32 FVoxelTerrainWorkerProcess::Serve(const FString& Parameters)
{
	FGuid Token;
	FString TokenText;
	uint32 Parent = 0;
	if (!FParse::Value(*Parameters, TEXT("ParentPid="), Parent) || !Parent ||
		!FParse::Value(*Parameters, TEXT("Session="), TokenText) || !FGuid::Parse(TokenText, Token)) return 1;
	FSocket* Listener = Sockets()->CreateSocket(NAME_Stream, TEXT("TerrainWorker"), FNetworkProtocolTypes::IPv4);
	if (!Listener) return 2;
	ON_SCOPE_EXIT { Sockets()->DestroySocket(Listener); };
	const int32 Slots = FMath::Max(1, FPlatformMisc::NumberOfCoresIncludingHyperthreads());
	TUniquePtr<FQueuedThreadPool> Pool(FQueuedThreadPool::Allocate());
	if (!Pool || !Pool->Create(Slots, 1024 * 1024, TPri_Normal, TEXT("Voxel Independent Worker"))) return 2;
	ON_SCOPE_EXIT { Pool->Destroy(); };
	if (!Listener->Bind(*Loopback(0)) || !Listener->Listen(Slots)) return 2;
	const FString File = ReadyPath(Token);
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
	if (!FFileHelper::SaveStringToFile(FString::FromInt(Listener->GetPortNo()), *(File + TEXT(".tmp"))) ||
		!IFileManager::Get().Move(*File, *(File + TEXT(".tmp")))) return 3;
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*File, false, true, true); };
	UE_LOG(LogTemp, Display, TEXT("Voxel Independent Worker ready pid=%u threads=%d"), FPlatformProcess::GetCurrentProcessId(), Slots);
	TArray<TUniquePtr<FWorkerJob>> Jobs;
	double NextPeerCheck = 0;
	while (FPlatformProcess::IsApplicationRunning(Parent) && !IsEngineExitRequested())
	{
		Jobs.RemoveAllSwap([](const TUniquePtr<FWorkerJob>& Job) { return Job->Future.IsReady(); });
		if (FPlatformTime::Seconds() >= NextPeerCheck)
		{
			NextPeerCheck = FPlatformTime::Seconds() + 0.025;
			for (const auto& Job : Jobs)
			{
				if (!Job->Computing.Load() || Job->Canceled.Load() ||
					!Job->Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::Zero())) continue;
				uint8 Probe;
				int32 Count = 0;
				if (!Job->Socket->Recv(&Probe, 1, Count, ESocketReceiveFlags::Peek))
					Job->Canceled.Store(true);
			}
		}
		bool bPending = false;
		if (Jobs.Num() >= Slots) { FPlatformProcess::SleepNoStats(0.001f); continue; }
		if (!Listener->WaitForPendingConnection(bPending, FTimespan::FromMilliseconds(25)) || !bPending) continue;
		if (FSocket* Socket = Listener->Accept(TEXT("TerrainWorkerRequest")))
		{
			auto Job = MakeUnique<FWorkerJob>();
			Job->Socket = Socket;
			Socket->SetNoDelay(true);
			Socket->SetNonBlocking(true);
			Job->Future = AsyncPool(*Pool, [Work = Job.Get(), Token] { ServeRequest(*Work, Token); });
			Jobs.Add(MoveTemp(Job));
		}
	}
	for (auto& Job : Jobs) Job->Canceled.Store(true);
	for (auto& Job : Jobs) Job->Future.Wait();
	return 0;
}
