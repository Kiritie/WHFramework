#include "Voxel/VoxelModule.h"

#include "GameFramework/Actor.h"
#include "Async/Async.h"
#include "Misc/ScopeExit.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"

bool UVoxelModule::IsSourceOwnedBy(const FGuid& InSource, const UObject* InOwner) const
{
	const FSource* Source = Sources.Find(InSource);
	return Source && InOwner && Source->Owner.Get() == InOwner;
}

EVoxelPlayerClaimPreparation UVoxelModule::PreparePlayerClaim(const FGuid& InSource, const UObject* InExpectedOwner,
	UObject* InPawn, const FGuid& InPawnIncarnation, const FVoxelPlayerClaimToken& InPreviousToken,
	const FVoxelStreamingSource& InDesiredSource, FVoxelPlayerClaimToken& OutToken)
{
	check(IsInGameThread());
	OutToken = {};
	FSource* Source = Sources.Find(InSource);
	const AActor* Actor = Cast<AActor>(InPawn);
	FIntVector CandidateCell;
	if (!IsReady() || !Source || !Source->Owner.IsValid() || !::IsValid(Actor) || Actor->GetWorld() != GetWorld() ||
		!InPawnIncarnation.IsValid() || Source->Value.Purpose != EVoxelStreamingSourcePurpose::InitialSpawn ||
		InDesiredSource.Purpose != EVoxelStreamingSourcePurpose::InitialSpawn ||
		!VoxelCoord::FromWorld(Actor->GetActorLocation(), BlockSize(), CandidateCell) || CandidateCell != InDesiredSource.Center)
	{
		return EVoxelPlayerClaimPreparation::SourceUnavailable;
	}
	if (InExpectedOwner ? Source->Owner.Get() != InExpectedOwner :
		!ReadinessRuntime.IsCurrent(Source->PlayerClaim, InPreviousToken, InPawn))
	{
		return EVoxelPlayerClaimPreparation::SourceUnavailable;
	}
	const FVoxelPlayerClaimState& Existing = Source->PlayerClaim;
	if (Existing.bPlayerOwned || (Existing.Token.IsValid() && Existing.Pawn.IsValid() &&
		(Existing.Pawn.Get() != InPawn || Existing.Token.PawnIncarnation != InPawnIncarnation)))
	{
		return EVoxelPlayerClaimPreparation::ClaimConflict;
	}
	const bool bCandidateChanged = Source->Value.Center != CandidateCell;
	if (bCandidateChanged && Source->CandidateRevision == MAX_uint64)
	{
		return EVoxelPlayerClaimPreparation::Rejected;
	}
	FVoxelPlayerClaimToken Identity;
	Identity.WorldEpoch = Epoch;
	Identity.SourceId = InSource;
	Identity.SourceIncarnation = Source->Value.RegistrationOrder;
	Identity.CandidateRevision = Source->CandidateRevision + (bCandidateChanged ? 1 : 0);
	Identity.ControlRevision = Source->ControlRevision;
	Identity.PawnIncarnation = InPawnIncarnation;
	Identity.CandidateCell = CandidateCell;
	const FVoxelPlayerClaimToken PreviousToken = Source->PlayerClaim.Token;
	FVoxelPlayerClaimState NextClaim = bCandidateChanged ? FVoxelPlayerClaimState() : Source->PlayerClaim;
	FVoxelWorldReadinessRuntime NextReadiness = ReadinessRuntime;
	FVoxelPlayerClaimToken Prepared;
	FVoxelStreamingSource Desired = InDesiredSource;
	if (Desired.bLocalView && Source->Value.bLocalView)
	{
		// 玩家物理坐标参与接管检查；启动精度分区继续沿用原来的视觉输入。
		Desired.InitialLayoutCenter = Source->Value.GetLayoutCenter();
		Desired.VerticalFovDegrees = Source->Value.VerticalFovDegrees;
		Desired.ViewportHeightPixels = Source->Value.ViewportHeightPixels;
	}
	if (!NextReadiness.PreparePlayerClaim(NextClaim, Identity, InPawn, Prepared) || !UpdateSource(InSource, Desired))
	{
		return EVoxelPlayerClaimPreparation::Rejected;
	}
	check(Source->CandidateRevision == Identity.CandidateRevision);
	ReadinessRuntime = MoveTemp(NextReadiness);
	Source->PlayerClaim = MoveTemp(NextClaim);
	if (!(PreviousToken == Prepared)) Source->ClaimVerification.Reset();
	OutToken = Prepared;
	return EVoxelPlayerClaimPreparation::Prepared;
}

bool UVoxelModule::RelinquishPlayerClaim(const FVoxelPlayerClaimToken& InToken, UObject* InPawn, const UObject* InExpectedOwner)
{
	check(IsInGameThread());
	FSource* Source = Sources.Find(InToken.SourceId);
	const AActor* Actor = Cast<AActor>(InPawn);
	if (!Source || !InExpectedOwner || Source->Owner.Get() != InExpectedOwner || !::IsValid(Actor) ||
		Actor->GetWorld() != GetWorld() || InToken.WorldEpoch != Epoch ||
		InToken.SourceIncarnation != Source->Value.RegistrationOrder || InToken.ControlRevision != Source->ControlRevision ||
		Source->PlayerClaim.bPlayerOwned || !ReadinessRuntime.IsCurrent(Source->PlayerClaim, InToken, InPawn))
	{
		return false;
	}
	// 来源仍由同一角色的未提交凭证控制，转移托管不改变候选或覆盖合同。
	Source->Owner = InPawn;
	check(SourceRevision < MAX_uint64);
	++SourceRevision;
	bInterestDirty = true;
	return true;
}

bool UVoxelModule::CommitPlayerClaim(const FVoxelPlayerClaimToken& InToken, UObject* InPawn)
{
	check(IsInGameThread());
	FSource* Source = Sources.Find(InToken.SourceId);
	const AActor* Actor = Cast<AActor>(InPawn);
	FIntVector Cell;
	if (!IsReady() || !Source || !Actor || InToken.WorldEpoch != Epoch ||
		InToken.SourceIncarnation != Source->Value.RegistrationOrder ||
		InToken.CandidateRevision != Source->CandidateRevision ||
		!VoxelCoord::FromWorld(Actor->GetActorLocation(), BlockSize(), Cell) || Cell != InToken.CandidateCell) return false;
	if (Source->PlayerClaim.bPlayerOwned) return IsPlayerClaimCommitted(InToken, InPawn);
	if (Source->ControlRevision != InToken.ControlRevision || Source->ClaimContractRevision != Source->ContractRevision ||
		Source->ClaimContentRevision != Runtime->GetContentRevision() ||
		!IsSourceAdmittedAt(InToken.SourceId, InToken.CandidateCell, InToken.WorldEpoch) ||
		!ReadinessRuntime.CommitPlayerClaim(Source->PlayerClaim, InToken, InPawn)) return false;
	check(Source->ControlRevision < MAX_uint64);
	Source->Owner = InPawn;
	Source->Value.Purpose = EVoxelStreamingSourcePurpose::Observer;
	// 出生接管确认的是目标位置；后续移动预测从这里开始，不扫掠出生前的位置。
	Source->LastAcceptedPosition = InToken.CandidateCell;
	++Source->ControlRevision;
	Source->ClaimVerification.Reset();
	// 只转移原记录的控制权。原窗口、Anchor 和所有驻留计数不经过零。
	check(SourceRevision < MAX_uint64);
	++SourceRevision;
	bInterestDirty = true;
	return true;
}

void UVoxelModule::AbortPlayerClaim(const FVoxelPlayerClaimToken& InToken)
{
	check(IsInGameThread());
	if (FSource* Source = Sources.Find(InToken.SourceId); Source &&
		ReadinessRuntime.AbortPlayerClaim(Source->PlayerClaim, InToken))
	{
		Source->ClaimVerification.Reset();
		Source->ClaimContractRevision = 0;
	}
}

bool UVoxelModule::IsPlayerClaimCommitted(const FVoxelPlayerClaimToken& InToken, const UObject* InPawn) const
{
	const FSource* Source = Sources.Find(InToken.SourceId);
	return IsReady() && Source && InToken.WorldEpoch == Epoch &&
		InToken.SourceIncarnation == Source->Value.RegistrationOrder &&
		Source->PlayerClaim.bPlayerOwned && ReadinessRuntime.IsCurrent(Source->PlayerClaim, InToken, InPawn) &&
		Source->Owner.Get() == InPawn;
}

FVoxelGameThreadContinuation UVoxelModule::VerifyPlayerClaimSteps(FVoxelPlayerClaimToken InToken,
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> InInterest)
{
	ON_SCOPE_EXIT
	{
		// 固定需求根可能跨过多次全局提交；在后台释放最后一个旧根读者。
		AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask,
			[Pinned = MoveTemp(InInterest)]() mutable { Pinned.Reset(); });
	};
	const FVoxelSourceInterest* Interest = InInterest->Sources.Find(InToken.SourceId);
	if (!Interest || Interest->Source.Center != InToken.CandidateCell) co_return;
	const uint64 ContractRevision = Sources.FindChecked(InToken.SourceId).ContractRevision;
	auto IsCurrent = [this, InToken, ContractRevision]()
	{
		const FSource* Source = Sources.Find(InToken.SourceId);
		return Source && Source->PlayerClaim.Token == InToken && Source->PlayerClaim.Pawn.IsValid() &&
			InToken.WorldEpoch == Epoch && InToken.SourceIncarnation == Source->Value.RegistrationOrder &&
			InToken.CandidateRevision == Source->CandidateRevision && InToken.ControlRevision == Source->ControlRevision &&
			IsSourceAdmittedAt(InToken.SourceId, InToken.CandidateCell, InToken.WorldEpoch) &&
			Source->ContractRevision == ContractRevision &&
			Source->ClaimContentRevision == Runtime->GetContentRevision();
	};
	for (const FIntVector& Key : Interest->DataSections)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (!IsCurrent()) co_return;
		const FVoxelSection* Section = Runtime->FindSection(Key);
		if (!Section || Section->Status != EVoxelSectionStatus::DataReady) co_return;
	}
	for (const FIntVector& Key : Interest->CollisionSections)
	{
		if (Interest->FineResidency && !Interest->FineResidency->GetGuard().Contains(Key) &&
			!Interest->SimulationSections.Contains(Key)) continue;
		co_await FVoxelGameThreadContinuation::Yield();
		if (!IsCurrent() || !IsCollisionReady(Key)) co_return;
	}
	if (!IsCurrent()) co_return;
	Sources.FindChecked(InToken.SourceId).PlayerClaim.bSpawnCoreReady = true;
	// 出生等待必要的近身碰撞和模拟驻留；其余地形继续后台准备。
	// 玩家移动仍由 IsTerrainSafeAt 检查目标位置的地形与碰撞，不能提前进入未就绪区域。
	for (const FIntVector& Key : Interest->SimulationSections)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (!IsCurrent() || !SimulationSections.Contains(Key)) co_return;
	}
	if (IsCurrent()) Sources.FindChecked(InToken.SourceId).PlayerClaim.bResidencyReady = true;
}

void UVoxelModule::AdvancePlayerClaims()
{
	const double Deadline = TerrainFrameContext.Deadline(0.05);
	const auto Render = ViewManager ? ViewManager->CapturePresentedSnapshot() : nullptr;
	const auto Physics = CollisionPresenter ? CollisionPresenter->CaptureSnapshot() : nullptr;
	const uint64 RenderSerial = Render ? Render->GetSerial() : 0;
	const uint64 PhysicsSerial = Physics ? Physics->Serial : 0;
	const uint64 DataReadyRevision = Runtime->GetDataReadyRevision();
	bool bAdvancedClaim = false;
#if !UE_BUILD_SHIPPING
	static double NextClaimDiagnostic = 0.0;
	const bool bLogClaim = FPlatformTime::Seconds() >= NextClaimDiagnostic;
	if (bLogClaim) NextClaimDiagnostic = FPlatformTime::Seconds() + 5.0;
#endif
	for (auto& Pair : Sources)
	{
		if (bAdvancedClaim && FPlatformTime::Seconds() >= Deadline) break;
		FSource& Source = Pair.Value;
		const bool bExactAdmitted = Source.PlayerClaim.Token.IsValid() &&
			IsSourceAdmittedAt(Pair.Key, Source.PlayerClaim.Token.CandidateCell, Source.PlayerClaim.Token.WorldEpoch);
#if !UE_BUILD_SHIPPING
		if (bLogClaim && !Source.PlayerClaim.bPlayerOwned)
		{
			int32 MissingData = 0, MissingCollision = 0, MissingSimulation = 0;
			FString MissingCollisionKeys;
			if (const auto* Interest = CurrentInterest->Sources.Find(Pair.Key))
			{
				for (const auto& Key : Interest->DataSections)
				{
					const auto* Section = Runtime->FindSection(Key);
					MissingData += !Section || Section->Status != EVoxelSectionStatus::DataReady;
				}
				for (const auto& Key : Interest->CollisionSections)
				{
					if (IsCollisionReady(Key)) continue;
					if (++MissingCollision <= 3)
					{
						const FString Details = CollisionPresenter ? CollisionPresenter->DescribePendingCollision(Key) : TEXT("presenter=0");
						MissingCollisionKeys += FString::Printf(TEXT(" [%s %s]"), *Key.ToString(), *Details);
					}
				}
				for (const auto& Key : Interest->SimulationSections) MissingSimulation += !SimulationSections.Contains(Key);
			}
			const FVoxelSourceInterest* Accepted = CurrentInterest->Sources.Find(Pair.Key);
			const FString AcceptedCenter = Accepted ? Accepted->Source.Center.ToString() : TEXT("<none>");
			UE_LOG(LogTemp, Display, TEXT("Birth claim: token=%d pawn=%d admitted=%d core=%d residency=%d complete=%d contract=%llu/%llu content=%llu/%llu missingData=%d missingCollision=%d missingSimulation=%d source=%s candidate=%s accepted=%s exactAdmitted=%d verificationPending=%d dataRevision=%llu/%llu collisionKeys=%s"),
				Source.PlayerClaim.Token.IsValid(), Source.PlayerClaim.Pawn.IsValid(), IsSourceAdmitted(Pair.Key),
				Source.PlayerClaim.bSpawnCoreReady, Source.PlayerClaim.bResidencyReady, Source.ClaimVerification.IsComplete(),
				Source.ClaimContractRevision, Source.ContractRevision, Source.ClaimContentRevision, Runtime->GetContentRevision(),
				MissingData, MissingCollision, MissingSimulation, *Pair.Key.ToString(),
				*Source.PlayerClaim.Token.CandidateCell.ToString(), *AcceptedCenter, bExactAdmitted,
				Source.PlayerClaim.bVerificationPending, Source.PlayerClaim.VerificationDataReadyRevision, DataReadyRevision, *MissingCollisionKeys);
		}
#endif
		if (!Source.PlayerClaim.Token.IsValid() || Source.PlayerClaim.bPlayerOwned) continue;
		if (!Source.PlayerClaim.Pawn.IsValid())
		{
			ReadinessRuntime.AbortPlayerClaim(Source.PlayerClaim, Source.PlayerClaim.Token);
			Source.ClaimVerification.Reset();
			continue;
		}
		if (!bExactAdmitted)
		{
			Source.PlayerClaim.ClearEvidence();
			Source.PlayerClaim.bVerificationPending = true;
			Source.ClaimVerification.Reset();
			continue;
		}
		const bool bInputsChanged = Source.PlayerClaim.bVerificationPending ||
			Source.ClaimContractRevision != Source.ContractRevision ||
			Source.ClaimContentRevision != Runtime->GetContentRevision();
		const bool bCoverageChanged = Source.ClaimRenderSerial != RenderSerial || Source.ClaimPhysicsSerial != PhysicsSerial ||
			Source.ClaimSimulationRevision != SimulationResidencyRevision ||
			Source.PlayerClaim.VerificationDataReadyRevision != DataReadyRevision;
		if (bInputsChanged || (!Source.PlayerClaim.bResidencyReady && Source.ClaimVerification.IsComplete() && bCoverageChanged))
		{
			Source.PlayerClaim.ClearEvidence();
			Source.PlayerClaim.bVerificationPending = false;
			Source.PlayerClaim.VerificationDataReadyRevision = DataReadyRevision;
			Source.ClaimContractRevision = Source.ContractRevision;
			Source.ClaimContentRevision = Runtime->GetContentRevision();
			Source.ClaimRenderSerial = RenderSerial;
			Source.ClaimPhysicsSerial = PhysicsSerial;
			Source.ClaimSimulationRevision = SimulationResidencyRevision;
			Source.ClaimVerification = VerifyPlayerClaimSteps(Source.PlayerClaim.Token, CurrentInterest);
		}
		// 出生确认不能被持续发布耗尽帧预算而饿死；至少推进一个有界步骤，其余仍遵守期限。
		while (!Source.ClaimVerification.IsComplete() && (!bAdvancedClaim || FPlatformTime::Seconds() < Deadline))
		{
			Source.ClaimVerification.Resume();
			bAdvancedClaim = true;
		}
	}
}
