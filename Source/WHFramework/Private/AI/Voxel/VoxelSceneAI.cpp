#include "AI/Voxel/VoxelSceneAI.h"

#include "Ability/Inventory/InventoryModule.h"
#include "AI/AIRequestSession.h"
#include "Async/Async.h"
#include "DrawDebugHelpers.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "AI/Voxel/VoxelSceneAIContract.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"

#include "Voxel/Interaction/VoxelEditTypes.h"
#include "Voxel/Interaction/VoxelEditTransaction.h"
#include "Voxel/Interaction/VoxelSceneEditing.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Prefabs/VoxelPrefabEditCapture.h"
#include "Voxel/VoxelModule.h"

UVoxelSceneAI::UVoxelSceneAI()
{
	Settings = CreateDefaultSubobject<UVoxelSceneAIOptions>(TEXT("AISettings"));
	Min = FIntVector(-VoxelBlock::MaxAbsCoordinate, -VoxelBlock::MaxAbsCoordinate, 0);
	Max = FIntVector(VoxelBlock::MaxAbsCoordinate, VoxelBlock::MaxAbsCoordinate, VoxelBlock::MaxAbsCoordinate);
}

void UVoxelSceneAI::SetStatus(FString InStatus, bool bInError)
{
	Status = MoveTemp(InStatus);
	bStatusError = bInError;
	OnStatusChanged.Broadcast();
}

void UVoxelSceneAI::Terminate()
{
	Cancel();
	Session.Reset();
}

void UVoxelSceneAI::Refresh(float InDeltaTime)
{
	if (!HasCandidate()) return;
	UWorld* World = GetWorld();
	const UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	const UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Voxel ? Voxel->GetRegistry() : nullptr;
	if (!World || World != FrozenWorld.Get() || !Voxel || !Voxel->IsReady() || Voxel->GetWorldEpoch() != FrozenVoxelWorldEpoch ||
		!Inventory || Inventory->GetWorldEpoch() != FrozenWorldEpoch || !Registry || Registry->Hash != FrozenRegistryHash)
	{
		ClearCandidate();
		SetStatus(TEXT("The world or voxel registry changed; the candidate was discarded."), true);
		return;
	}
	CandidateValidationElapsed += InDeltaTime;
	if (CandidateValidationElapsed >= 0.25f)
	{
		CandidateValidationElapsed = 0.f;
		const TSharedPtr<const FVoxelShapeRegistry, ESPMode::ThreadSafe> Shapes = Voxel->GetShapes();
		FString Error;
		if (!Shapes || !Voxel->GetRuntime() || !FVoxelSceneEditing::ValidateCandidate(*Registry, *Voxel->GetRuntime(), *Shapes, Candidate, Error))
		{
			ClearCandidate();
			SetStatus(Error.IsEmpty() ? TEXT("The scene is unavailable; the candidate was discarded.") : Error + TEXT(" The candidate was discarded."), true);
			return;
		}
	}
	const double Size = Voxel->BlockSize();
	for (const FVoxelCellEdit& Cell : Candidate)
	{
		const FVector Center = (FVector(Cell.Position) + FVector(0.5)) * Size;
		const FColor Color = Cell.Value.IsAir() ? FColor::Red : Cell.Expected.IsAir() ? FColor::Green : FColor::Yellow;
		DrawDebugBox(World, Center, FVector(Size * 0.48), Color, false, -1.0f, 0, 1.0f);
	}
	for (const FIntVector& Cell : ObjectPreview)
	{
		const FVector Center = (FVector(Cell) + FVector(0.5)) * Size;
		DrawDebugBox(World, Center, FVector(Size * 0.47), FColor::Cyan, false, -1.0f, 0, 2.0f);
	}
}

bool UVoxelSceneAI::Generate(const FString& InPrompt, FString& OutError)
{
	return GenerateWithImages(InPrompt, {}, OutError);
}

bool UVoxelSceneAI::IsGenerating() const
{
	return CaptureJob.IsValid() || bPreparingInput || (Session.IsValid() && Session->IsRunning());
}

bool UVoxelSceneAI::GenerateWithImages(const FString& InPrompt, const TArray<FAIRequestImage>& InImages, FString& OutError)
{
	UWorld* World = GetWorld();
	UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
	if (!World || World->GetNetMode() != NM_Standalone || !Voxel || !Voxel->IsAuthority() || !Voxel->IsReady() ||
		!Inventory || !Inventory->IsReady() || !Settings || IsGenerating() || HasCandidate())
	{
		OutError = TEXT("Scene generation requires a ready standalone authority world and an available AI service.");
		return false;
	}
	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Voxel->GetRegistry();
	if (!Registry || !Voxel->GetRuntime() || !Voxel->GetShapes())
	{
		OutError = TEXT("Voxel registry, scene object registry, shapes or world data are unavailable.");
		return false;
	}
	const FAIRequestSettings RequestSettings = Settings->GetRequestSettings();
	const TSharedRef<FVoxelSceneEditContext> Context = MakeShared<FVoxelSceneEditContext>();
	Context->Origin = Origin;
	Context->Min = Min;
	Context->Max = Max;
	Context->AllowedTypes = AllowedTypes;
	Context->MaxCells = MaxCells;
	Context->BlockSizeCm = Voxel->BlockSize();
	TMap<FString, uint16> Types;
	if (!FVoxelSceneEditing::ValidateContext(*Context, *Registry, Types, OutError)) return false;
	if (InPrompt.TrimStartAndEnd().IsEmpty() || InPrompt.Len() > 16384)
	{
		OutError = TEXT("A scene description of at most 16384 characters is required.");
		return false;
	}
	const TWeakObjectPtr<UVoxelSceneAI> WeakThis(this);
	const FName Provider = Settings->Provider;
	const int32 MaxRequests = Settings->MaxRequests;
	const int64 TokenBudget = Settings->SessionOutputTokenBudget;
	PreparationId = FGuid::NewGuid();
	const FGuid ThisPreparation = PreparationId;
	PreparationCancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
	const TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation = PreparationCancellation.ToSharedRef();
	CaptureJob = FVoxelPrefabEditCapture::Start(*Voxel, [WeakThis, Context, Registry, RequestSettings, Provider, MaxRequests, TokenBudget, ThisPreparation, Cancellation, Prompt = InPrompt, Images = InImages](bool bSuccess, TArray<FVoxelCellEdit> ExistingEdits, TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Snapshot, FString Error) mutable
	{
		UVoxelSceneAI* Component = WeakThis.Get();
		if (!Component || Component->PreparationId != ThisPreparation) return;
		Component->CaptureJob.Reset();
		UWorld* CurrentWorld = Component->GetWorld();
		UVoxelModule* CurrentVoxel = CurrentWorld ? UVoxelModule::GetPtr(CurrentWorld) : nullptr;
		UInventoryModule* CurrentInventory = CurrentWorld ? UInventoryModule::GetPtr(CurrentWorld) : nullptr;
		const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> CurrentRegistry = CurrentVoxel ? CurrentVoxel->GetRegistry() : nullptr;
		if (!bSuccess || !Snapshot || CurrentWorld != Component->FrozenWorld.Get() || !CurrentVoxel || !CurrentVoxel->IsReady() ||
			CurrentVoxel->GetWorldEpoch() != Component->FrozenVoxelWorldEpoch || !CurrentInventory || CurrentInventory->GetWorldEpoch() != Component->FrozenWorldEpoch ||
			!CurrentRegistry || CurrentRegistry->Hash != Component->FrozenRegistryHash)
		{
			Component->SetStatus(Error.IsEmpty() ? TEXT("The world changed while reading modified blocks.") : Error, true);
			Component->PreparationCancellation.Reset();
			Component->PreparationId.Invalidate();
			Component->FrozenContext.Reset();
			return;
		}
		if (!FVoxelSceneAIContract::CaptureObjects(*Context, *CurrentVoxel, *CurrentInventory, Error))
		{
			Component->FrozenContext.Reset();
			Component->PreparationCancellation.Reset();
			Component->PreparationId.Invalidate();
			Component->SetStatus(Error.IsEmpty() ? TEXT("Could not capture scene objects.") : Error, true);
			return;
		}
		Component->bPreparingInput = true;
		Component->SetStatus(TEXT("Preparing modified block context."));
		const uint64 ContentRevision = CurrentVoxel->GetRuntime()->GetContentRevision();
		Async(EAsyncExecution::ThreadPool, [WeakThis, Context, Registry, Snapshot = MoveTemp(Snapshot), ExistingEdits = MoveTemp(ExistingEdits), RequestSettings, Provider, MaxRequests, TokenBudget, ThisPreparation, ContentRevision, Cancellation, Prompt = MoveTemp(Prompt), Images = MoveTemp(Images)]() mutable
		{
			FString PreparationError;
			const bool bPrepared = FVoxelSceneAIContract::CaptureWorldContext(*Context, *Registry, *Snapshot, ExistingEdits, PreparationError, &Cancellation.Get());
			AsyncTask(ENamedThreads::GameThread, [WeakThis, Context, Registry, RequestSettings, Provider, MaxRequests, TokenBudget, ThisPreparation, ContentRevision, Prompt = MoveTemp(Prompt), Images = MoveTemp(Images), bPrepared, PreparationError = MoveTemp(PreparationError)]() mutable
			{
				UVoxelSceneAI* Owner = WeakThis.Get();
				if (!Owner || Owner->PreparationId != ThisPreparation) return;
				Owner->bPreparingInput = false;
				Owner->PreparationCancellation.Reset();
				UWorld* World = Owner->GetWorld();
				UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
				UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
				const auto CurrentRegistry = Voxel ? Voxel->GetRegistry() : nullptr;
				if (!bPrepared || World != Owner->FrozenWorld.Get() || !Voxel || !Voxel->IsReady() || !Voxel->GetRuntime() ||
					Voxel->GetWorldEpoch() != Owner->FrozenVoxelWorldEpoch || Voxel->GetRuntime()->GetContentRevision() != ContentRevision ||
					!Inventory || Inventory->GetWorldEpoch() != Owner->FrozenWorldEpoch || !CurrentRegistry || CurrentRegistry->Hash != Owner->FrozenRegistryHash)
				{
					Owner->SetStatus(PreparationError.IsEmpty() ? TEXT("The world changed while preparing the request; generate again.") : PreparationError, true);
					Owner->FrozenContext.Reset();
					return;
				}
				FAIRequestInput Input;
				if (!FVoxelSceneAIContract::BuildInput(*Context, *Registry, Prompt, Input, PreparationError))
				{
					Owner->SetStatus(PreparationError, true);
					Owner->FrozenContext.Reset();
					return;
				}
				FText RequestError;
				Input.Images = MoveTemp(Images);
				if (!Input.Images.IsEmpty())
				{
					TArray<FString> Views;
					for (const FAIRequestImage& Image : Input.Images) Views.Add(Image.DisplayName);
					Input.Instructions += TEXT(" Attached image directions, in order: ") + FString::Join(Views, TEXT(", ")) + TEXT(".");
				}
				if (!Owner->Session.IsValid()) Owner->Session = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();
				if (!Owner->Session->Start(Provider, RequestSettings, Input, MaxRequests, TokenBudget, [WeakThis, ThisPreparation](const FAIRequestResult& Result)
				{
					if (UVoxelSceneAI* Target = WeakThis.Get(); Target && Target->PreparationId == ThisPreparation) Target->Complete(Result);
				}, RequestError))
				{
					Owner->SetStatus(RequestError.ToString(), true);
					Owner->FrozenContext.Reset();
					return;
				}
				Owner->SetStatus(TEXT("Generating a scene candidate."));
			});
		});
	}, OutError);
	if (!CaptureJob.IsValid())
	{
		PreparationCancellation.Reset();
		PreparationId.Invalidate();
		return false;
	}
	ClearCandidate();
	FrozenContext = Context;
	FrozenWorld = World;
	FrozenWorldEpoch = Inventory->GetWorldEpoch();
	FrozenVoxelWorldEpoch = Voxel->GetWorldEpoch();
	FrozenRegistryHash = Registry->Hash;
	SetStatus(TEXT("Reading modified blocks."));
	OutError.Reset();
	return true;
}

void UVoxelSceneAI::Complete(const FAIRequestResult& InResult)
{
	UWorld* World = GetWorld();
	UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
	if (InResult.Status != EAIRequestStatus::Ready)
	{
		SetStatus(InResult.Message.ToString(), true);
		FrozenContext.Reset();
		return;
	}
	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Voxel ? Voxel->GetRegistry() : nullptr;
	const TSharedPtr<const FVoxelShapeRegistry, ESPMode::ThreadSafe> Shapes = Voxel ? Voxel->GetShapes() : nullptr;
	if (!FrozenContext || World != FrozenWorld.Get() || !Voxel || !Voxel->IsReady() || !Voxel->GetRuntime() || !Inventory ||
		Inventory->GetWorldEpoch() != FrozenWorldEpoch || Voxel->GetWorldEpoch() != FrozenVoxelWorldEpoch || !Registry || Registry->Hash != FrozenRegistryHash || !Shapes)
	{
		SetStatus(TEXT("The world or voxel registry changed while generating; discard this result."), true);
		FrozenContext.Reset();
		return;
	}
	FString Summary;
	FString Error;
	FInventoryBatchRequest ObjectBatch;
	if (!FVoxelSceneEditing::BuildPlan(*FrozenContext, *Registry, *Voxel->GetRuntime(), *Shapes, InResult.ArgumentsJson, Candidate, Summary, Error) ||
		!FVoxelSceneAIContract::BuildObjectChanges(*FrozenContext, *Voxel, *Inventory, InResult.ArgumentsJson, ObjectBatch, ObjectPreview, Error) ||
		(Candidate.IsEmpty() && ObjectBatch.DomainChanges.IsEmpty()))
	{
		ClearCandidate();
		SetStatus(Error.IsEmpty() ? TEXT("The proposal contains no changes.") : Error, true);
		return;
	}
	CandidateArguments = InResult.ArgumentsJson;
	CandidateDetails = FString::Printf(TEXT("%d block edits, %d object edits. Green adds, yellow replaces, red removes, cyan marks object footprints."),
		Candidate.Num(), ObjectBatch.DomainChanges.Num());
	SetStatus(Summary);
}

bool UVoxelSceneAI::Confirm(FString& OutError)
{
	UWorld* World = GetWorld();
	UVoxelModule* Voxel = World ? UVoxelModule::GetPtr(World) : nullptr;
	UInventoryModule* Inventory = World ? UInventoryModule::GetPtr(World) : nullptr;
	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Voxel ? Voxel->GetRegistry() : nullptr;
	const auto Shapes = Voxel ? Voxel->GetShapes() : nullptr;
	if (!HasCandidate() || !FrozenContext || !World || World->GetNetMode() != NM_Standalone || World != FrozenWorld.Get() ||
		!Voxel || !Voxel->IsAuthority() || !Voxel->IsReady() || !Voxel->GetRuntime() || !Shapes ||
		Voxel->GetWorldEpoch() != FrozenVoxelWorldEpoch || !Inventory || Inventory->GetWorldEpoch() != FrozenWorldEpoch || !Registry || Registry->Hash != FrozenRegistryHash)
	{
		OutError = TEXT("The candidate or its authority world is no longer current.");
		return false;
	}
	FInventoryCommandResult Result;
	FVoxelInteractionPlan Plan;
	Plan.Cells = Candidate;
	Plan.EventId = FGuid::NewGuid();
	Plan.ObjectAction = TEXT("World.ApplyPrefab");
	FInventoryBatchRequest Batch;
	TArray<FIntVector> Preview;
	if ((!Candidate.IsEmpty() && !FVoxelSceneEditing::ValidateCandidate(*Registry, *Voxel->GetRuntime(), *Shapes, Candidate, OutError)) ||
		!FVoxelSceneAIContract::BuildObjectChanges(*FrozenContext, *Voxel, *Inventory, CandidateArguments, Batch, Preview, OutError) ||
		!Voxel->ExecuteInventoryWorldEdit(Plan, nullptr, Batch, Inventory->MakeServerAuthority(Inventory->GetWorldId(), Plan.ObjectAction), Result, OutError))
	{
		if (Result.Code == EInventoryResultCode::ConfirmationPending)
		{
			ClearCandidate();
			OutError = TEXT("The edit was submitted but its final result is not yet confirmed; inspect world state before retrying.");
		}
		SetStatus(OutError, true);
		return false;
	}
	ClearCandidate();
	SetStatus(TEXT("Scene candidate applied."));
	OutError.Reset();
	return true;
}

void UVoxelSceneAI::Cancel()
{
	if (PreparationCancellation.IsValid()) PreparationCancellation->Store(true);
	PreparationCancellation.Reset();
	PreparationId.Invalidate();
	bPreparingInput = false;
	if (CaptureJob.IsValid()) CaptureJob->Cancel();
	CaptureJob.Reset();
	if (Session.IsValid()) Session->Cancel();
	ClearCandidate();
	SetStatus(TEXT("Cancelled."));
}

void UVoxelSceneAI::Discard()
{
	if (!HasCandidate()) return;
	ClearCandidate();
	SetStatus(TEXT("Changes discarded."));
}

void UVoxelSceneAI::ClearCandidate()
{
	Candidate.Reset();
	ObjectPreview.Reset();
	CandidateArguments.Reset();
	CandidateDetails.Reset();
	CandidateValidationElapsed = 0.f;
	FrozenContext.Reset();
}
