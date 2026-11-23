#include "Voxel/Authoring/VoxelAssetThumbnailRenderer.h"

#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "ObjectTools.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"
#include "SceneView.h"
#include "ThumbnailHelpers.h"
#include "ThumbnailRendering/SceneThumbnailInfo.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ObjectThumbnail.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#endif

struct FVoxelAssetThumbnailJob
{
	TAtomic<bool> bCancelled = false;
	TAtomic<bool> bDone = false;
	TFuture<void> Future;
	FGuid Revision;
	FVoxelAssetData Data;
	FVoxelAssetMeshResult Mesh;
	FString Error;
	bool bSuccess = false;
};

class FVoxelAssetThumbnailScene final : public FThumbnailPreviewScene
{
public:
	FVoxelAssetThumbnailFraming Framing;
	FVoxelAssetThumbnailScene()
	{
		Component = NewObject<UProceduralMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		AddComponent(Component, FTransform::Identity);
	}

	void SetMesh(const FVoxelAssetThumbnailJob& InJob)
	{
		Component->SetWorldTransform(FTransform::Identity);
		Component->ClearAllMeshSections();
		Component->EmptyOverrideMaterials();
		Materials.RemoveAll([](const auto& Entry) { return !Entry.Value.IsValid(); });
		for (int32 Index = 0; Index < InJob.Mesh.Sections.Num(); ++Index)
		{
			const FVoxelAssetMeshSection& Section = InJob.Mesh.Sections[Index];
			Component->CreateMeshSection_LinearColor(Index, Section.Positions, Section.Indices, Section.Normals, Section.UVs, Section.Colors, TArray<FProcMeshTangent>(), false, false);
			const FVoxelAssetPalette* Palette = InJob.Data.Palette.FindByPredicate([&Section](const FVoxelAssetPalette& Entry) { return Entry.Id == Section.Palette; });
			if (Palette)
			{
				const auto* Cached = Materials.FindByPredicate([Palette](const auto& Entry)
				{
					const FVoxelAssetPalette& Recipe = Entry.Key;
					return Recipe.Material == Palette->Material && Recipe.Surface == Palette->Surface && Recipe.Roughness == Palette->Roughness &&
						Recipe.Metallic == Palette->Metallic && Recipe.Emissive == Palette->Emissive;
				});
				FString Error;
				UMaterialInterface* Material = Cached ? Cached->Value.Get() : FVoxelAssetBaker::CreateMaterial(*Palette, GetTransientPackage(), NAME_None, false, Error);
				if (Material)
				{
					if (!Cached) Materials.Emplace(*Palette, TWeakObjectPtr<UMaterialInterface>(Material));
					Material->EnsureIsComplete();
					Component->SetMaterial(Index, Material);
				}
			}
		}
		Component->UpdateBounds();
		const FBoxSphereBounds Bounds = Component->Bounds;
		Component->SetWorldLocation(-Bounds.Origin + FVector(0.0, 0.0, GetBoundsZOffset(Bounds)));
		Component->UpdateBounds();
		// Thumbnail saves render immediately, without waiting for the world's
		// normal end-of-frame component updates. Publish the new scene proxy now.
		Component->RecreateRenderState_Concurrent();
	}

protected:
	virtual void GetViewMatrixParameters(float InFOVDegrees, FVector& OutOrigin, float& OutOrbitPitch, float& OutOrbitYaw, float& OutOrbitZoom) const override
	{
		const FBoxSphereBounds Bounds = Component->Bounds;
		const USceneThumbnailInfo* Info = GetDefault<USceneThumbnailInfo>();
		const bool bCustom = Framing.bUseCustomBounds && !Framing.Center.ContainsNaN() && !Framing.HalfExtent.ContainsNaN() &&
			Framing.HalfExtent.GetMin() > 0.0;
		const FVector Focus = bCustom ? Component->GetComponentTransform().TransformPosition(Framing.Center) : Bounds.Origin;
		const float Radius = static_cast<float>(bCustom ? Framing.HalfExtent.Size() : Bounds.SphereRadius);
		OutOrigin = -Focus;
		OutOrbitPitch = FMath::Clamp(Info->OrbitPitch + Framing.PitchOffset, -89.9f, 89.9f);
		OutOrbitYaw = Info->OrbitYaw + Framing.YawOffset;
		OutOrbitZoom = FMath::Max(1.0f, Radius * 1.15f * FMath::Clamp(Framing.DistanceScale, 0.05f, 10.f) /
			FMath::Tan(FMath::DegreesToRadians(InFOVDegrees) * 0.5f) + Info->OrbitZoom);
	}

private:
	UProceduralMeshComponent* Component = nullptr;
	TArray<TPair<FVoxelAssetPalette, TWeakObjectPtr<UMaterialInterface>>> Materials;
};

struct FVoxelAssetThumbnailState
{
	struct FEntry
	{
		TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe> Job;
		uint64 LastUse = 0;
	};

	TMap<TWeakObjectPtr<UVoxelAsset>, FEntry> Entries;
	TArray<TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe>> Retired;
	TUniquePtr<FVoxelAssetThumbnailScene> Scene;
	TWeakObjectPtr<UVoxelAsset> DisplayedAsset;
	FGuid DisplayedRevision;
	FTSTicker::FDelegateHandle Ticker;
	uint64 UseSerial = 0;

	~FVoxelAssetThumbnailState()
	{
		if (Ticker.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(Ticker);
		for (TPair<TWeakObjectPtr<UVoxelAsset>, FEntry>& Entry : Entries) Retire(Entry.Value.Job);
		for (const TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe>& Job : Retired)
		{
			Job->bCancelled.Store(true);
			if (Job->Future.IsValid()) Job->Future.Wait();
		}
	}

	void Retire(const TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe>& InJob)
	{
		if (InJob)
		{
			InJob->bCancelled.Store(true);
			Retired.Add(InJob);
		}
	}

	bool Tick(float)
	{
		Retired.RemoveAll([](const TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe>& Job)
		{
			if (!Job->bDone.Load()) return false;
			if (Job->Future.IsValid()) Job->Future.Wait();
			return true;
		});
		bool bPending = !Retired.IsEmpty();
		for (auto Iterator = Entries.CreateIterator(); Iterator; ++Iterator)
		{
			UVoxelAsset* Asset = Iterator.Key().Get();
			FEntry& Entry = Iterator.Value();
			if (!Asset)
			{
				Retire(Entry.Job);
				Iterator.RemoveCurrent();
				bPending = true;
				continue;
			}
			if (!Entry.Job->bDone.Load())
			{
				bPending = true;
				continue;
			}
			if (Entry.Job->Future.IsValid())
			{
				Entry.Job->Future.Wait();
				Entry.Job->Future = TFuture<void>();
				if (Asset->Revision == Entry.Job->Revision)
				{
					// A save may have cached an incomplete image while this job ran.
					// Invalidate the package thumbnail as well as the browser's live view.
					if (FObjectThumbnail* Thumbnail = ThumbnailTools::GetThumbnailForObject(Asset))
					{
						Thumbnail->MarkAsDirty();
					}
					UThumbnailManager::Get().GetOnThumbnailDirtied().Broadcast(FSoftObjectPath(Asset));
				}
			}
		}
		if (!bPending) Ticker.Reset();
		return bPending;
	}

	const FVoxelAssetThumbnailJob* GetMesh(UVoxelAsset& InAsset, bool bWaitForResult = false)
	{
		FEntry& Entry = Entries.FindOrAdd(&InAsset);
		Entry.LastUse = ++UseSerial;
		if (!Entry.Job || Entry.Job->Revision != InAsset.Revision)
		{
			Retire(Entry.Job);
			Entry.Job = MakeShared<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe>();
			Entry.Job->Revision = InAsset.Revision;
			Entry.Job->Data = InAsset.Data;
			const TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe> Job = Entry.Job;
			Job->Future = Async(EAsyncExecution::ThreadPool, [Job, Mode = InAsset.RenderMode, PixelRenderParts = InAsset.PixelRenderParts]
			{
				Job->bSuccess = FVoxelAssetMesh::Build(Job->Data, Job->Mesh, Job->Error, &Job->bCancelled, FGuid(), true, Mode, PixelRenderParts);
				Job->bDone.Store(true);
			});
			if (!Ticker.IsValid()) Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FVoxelAssetThumbnailState::Tick), 0.1f);
		}
		// Bound the retained mesh data; active jobs are cancelled before eviction.
		while (Entries.Num() > 8)
		{
			TWeakObjectPtr<UVoxelAsset> OldestKey;
			uint64 OldestUse = MAX_uint64;
			for (auto Iterator = Entries.CreateIterator(); Iterator; ++Iterator)
			{
				if (Iterator.Value().LastUse < OldestUse)
				{
					OldestUse = Iterator.Value().LastUse;
					OldestKey = Iterator.Key();
				}
			}
			Retire(Entries.FindChecked(OldestKey).Job);
			Entries.Remove(OldestKey);
		}
		// Unreal may request a thumbnail as part of saving the package, before
		// the ticker has another opportunity to run. Never return an incomplete
		// image in that case: it would otherwise be persisted as a black thumbnail.
		if (bWaitForResult && Entry.Job->Future.IsValid()) Entry.Job->Future.Wait();
		return Entry.Job->bDone.Load() && Entry.Job->bSuccess ? Entry.Job.Get() : nullptr;
	}
};

void UVoxelAssetThumbnailRenderer::BeginDestroy()
{
	delete State;
	State = nullptr;
	Super::BeginDestroy();
}

bool UVoxelAssetThumbnailRenderer::CanVisualizeAsset(UObject* Object)
{
	return Cast<UVoxelAsset>(Object) != nullptr;
}

void UVoxelAssetThumbnailRenderer::Draw(UObject* Object, int32 X, int32 Y, uint32 Width, uint32 Height, FRenderTarget* Viewport, FCanvas* Canvas, bool bAdditionalViewFamily)
{
	UVoxelAsset* Asset = Cast<UVoxelAsset>(Object);
	if (!Asset) return;
	if (!State) State = new FVoxelAssetThumbnailState();
	const FVoxelAssetThumbnailJob* Job = State->GetMesh(*Asset, true);
	if (!Job || !Job->Mesh.Bounds.IsValid || Job->Mesh.Sections.IsEmpty()) return;
	if (!State->Scene) State->Scene = MakeUnique<FVoxelAssetThumbnailScene>();
	State->Scene->Framing = Asset->ThumbnailFraming;
	if (State->DisplayedAsset != Asset || State->DisplayedRevision != Job->Revision)
	{
		State->Scene->SetMesh(*Job);
		State->DisplayedAsset = Asset;
		State->DisplayedRevision = Job->Revision;
	}
	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(Viewport, State->Scene->GetScene(), FEngineShowFlags(ESFIM_Game))
		.SetTime(UThumbnailRenderer::GetTime()).SetAdditionalViewFamily(bAdditionalViewFamily));
	ViewFamily.EngineShowFlags.DisableAdvancedFeatures();
	ViewFamily.EngineShowFlags.MotionBlur = 0;
	ViewFamily.EngineShowFlags.LOD = 0;
	RenderViewFamily(Canvas, &ViewFamily, State->Scene->CreateView(&ViewFamily, X, Y, Width, Height));
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetSourceThumbnailTest, "WHFramework.VoxelAsset.Thumbnail.SourceRevision", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetSourceThumbnailTest::RunTest(const FString& Parameters)
{
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional);
	Asset->InitializeNewAsset();
	FVoxelAssetCell& Cell = Asset->Data.Parts[0].Cells.AddDefaulted_GetRef();
	Cell.Palette = Asset->Data.Palette[0].Id;
	FVoxelAssetThumbnailState State;
	State.GetMesh(*Asset);
	TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe> First = State.Entries.FindChecked(Asset).Job;
	First->Future.Wait();
	TestTrue(TEXT("An unbuilt source produces thumbnail geometry"), First->bSuccess && First->Mesh.VertexCount > 0);
	const int32 FirstVertices = First->Mesh.VertexCount;
	const FVoxelAssetCell Copy = Cell;
	FVoxelAssetCell& Added = Asset->Data.Parts[0].Cells.Add_GetRef(Copy);
	Added.Position = FIntVector(2, 0, 0);
	Asset->Revision = FGuid::NewGuid();
	State.GetMesh(*Asset);
	TSharedPtr<FVoxelAssetThumbnailJob, ESPMode::ThreadSafe> Second = State.Entries.FindChecked(Asset).Job;
	TestTrue(TEXT("A changed source uses a new thumbnail job"), First != Second && Second->Revision == Asset->Revision);
	Second->Future.Wait();
	TestTrue(TEXT("The changed source produces updated geometry"), Second->bSuccess && Second->Mesh.VertexCount > FirstVertices);
	Asset->Revision = FGuid::NewGuid();
	const FVoxelAssetThumbnailJob* SaveJob = State.GetMesh(*Asset, true);
	TestTrue(TEXT("A render requested immediately after an edit waits for the current source"), SaveJob && SaveJob->Revision == Asset->Revision && SaveJob->bDone.Load());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetThumbnailRenderTest, "WHFramework.VoxelAsset.Thumbnail.RenderSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetThumbnailRenderTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender())
	{
		AddError(TEXT("This test requires a rendering device."));
		return false;
	}
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(GetTransientPackage(), NAME_None, RF_Transient | RF_Transactional);
	Asset->InitializeNewAsset();
	FVoxelAssetCell& Cell = Asset->Data.Parts[0].Cells.AddDefaulted_GetRef();
	Cell.Palette = Asset->Data.Palette[0].Id;
	FObjectThumbnail First;
	ThumbnailTools::RenderThumbnail(Asset, 128, 128, ThumbnailTools::EThumbnailTextureFlushMode::NeverFlush, nullptr, &First);
	const TArray<uint8> FirstPixels = First.GetUncompressedImageData();
	TestEqual(TEXT("The first source thumbnail has pixels"), FirstPixels.Num(), 128 * 128 * 4);
	bool bHasVisiblePixel = false;
	for (int32 Index = 0; Index + 3 < FirstPixels.Num(); Index += 4)
	{
		bHasVisiblePixel |= FirstPixels[Index] != 0 || FirstPixels[Index + 1] != 0 || FirstPixels[Index + 2] != 0;
	}
	TestTrue(TEXT("The first render contains visible content"), bHasVisiblePixel);
	const FVoxelAssetCell Copy = Cell;
	FVoxelAssetCell& Added = Asset->Data.Parts[0].Cells.Add_GetRef(Copy);
	Added.Position = FIntVector(3, 1, 0);
	Asset->Revision = FGuid::NewGuid();
	FObjectThumbnail Second;
	ThumbnailTools::RenderThumbnail(Asset, 128, 128, ThumbnailTools::EThumbnailTextureFlushMode::NeverFlush, nullptr, &Second);
	const TArray<uint8>& SecondPixels = Second.GetUncompressedImageData();
	TestEqual(TEXT("The edited source thumbnail has pixels"), SecondPixels.Num(), 128 * 128 * 4);
	TestTrue(TEXT("An immediate render reflects the edited source"), FirstPixels != SecondPixels);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetThumbnailSaveTest, "WHFramework.VoxelAsset.Thumbnail.SaveImmediateEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetThumbnailSaveTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender() || IsRunningCommandlet() || !GEditor)
	{
		AddError(TEXT("This test requires a rendering editor."));
		return false;
	}
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackageName = TEXT("/Temp/VoxelThumbnail_") + Suffix;
	const FString Filename = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Automation"), TEXT("VoxelThumbnail_" ) + Suffix + TEXT(".uasset")));
	UPackage* Package = CreatePackage(*PackageName);
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(Package, *FPackageName::GetLongPackageAssetName(PackageName), RF_Public | RF_Standalone | RF_Transactional);
	Asset->InitializeNewAsset();
	// No build products are written in this test. /Temp is not a content mount,
	// so do not carry its synthetic output paths into source validation.
	Asset->Data.Paths.Meshes.Reset();
	Asset->Data.Paths.Materials.Reset();
	Asset->Data.Paths.Animations.Reset();
	Asset->Data.Paths.Textures.Reset();
	Asset->Data.Paths.DataAssets.Reset();
	Asset->Data.Paths.IconSources.Reset();
	FVoxelAssetCell& Cell = Asset->Data.Parts[0].Cells.AddDefaulted_GetRef();
	Cell.Palette = Asset->Data.Palette[0].Id;
	Asset->Data.Palette[0].Color = FLinearColor::Red;
	FVoxelAssetMeshResult VerifyMesh;
	FString MeshError;
	const bool bValidMesh = FVoxelAssetMesh::Build(Asset->Data, VerifyMesh, MeshError, nullptr, FGuid(), true);
	TestTrue(FString::Printf(TEXT("Temporary source geometry is valid: %s"), *MeshError), bValidMesh);
	FThumbnailRenderingInfo* RenderingInfo = UThumbnailManager::Get().GetRenderingInfo(Asset);
	AddInfo(FString::Printf(TEXT("Package asset thumbnail renderer: %s"), RenderingInfo && RenderingInfo->Renderer ? *RenderingInfo->Renderer->GetClass()->GetName() : TEXT("none")));
	// Thumbnail lookup reconstructs the package name from the on-disk path.
	// This temporary package deliberately lives in Saved instead of Content.
	const FString FullName = Asset->GetClass()->GetName() + TEXT(" ") + FPackageName::FilenameToLongPackageName(Filename) + TEXT(".") + Asset->GetName();
	const auto SaveAndRead = [&]() -> TArray<uint8>
	{
		Asset->PostEditChange();
		Asset->MarkPackageDirty();
		// UE intentionally skips package thumbnail generation during automation.
		// Exercise the same save path used by an interactive editor instead.
		{
			TGuardValue<bool> InteractiveSave(GIsAutomationTesting, false);
			GEditor->Exec(nullptr, *FString::Printf(TEXT("OBJ SAVEPACKAGE PACKAGE=\"%s\" FILE=\"%s\" SILENT=true"), *PackageName, *Filename));
		}
		FThumbnailMap Loaded;
		TSet<FName> Names;
		Names.Add(FName(*FullName));
		if (!ThumbnailTools::LoadThumbnailsFromPackage(Filename, Names, Loaded)) return {};
		const FObjectThumbnail* Thumbnail = Loaded.Find(FName(*FullName));
		return Thumbnail ? Thumbnail->GetUncompressedImageData() : TArray<uint8>();
	};
	const TArray<uint8> Before = SaveAndRead();
	TestTrue(TEXT("The first save persists a thumbnail"), !Before.IsEmpty());
	auto CountPalettePixels = [](const TArray<uint8>& BGRA, int32 Channel)
	{
		int32 Count = 0;
		for (int32 Index = 0; Index + 3 < BGRA.Num(); Index += 4)
		{
			const int32 Other = 2 - Channel;
			if (BGRA[Index + Channel] > FMath::Max(BGRA[Index + Other], BGRA[Index + 1]) + 30) ++Count;
		}
		return Count;
	};
	TestTrue(TEXT("First saved thumbnail contains the red authored surface"), CountPalettePixels(Before, 2) > 16);
	const FVoxelAssetCell Copy = Cell;
	FVoxelAssetCell& Added = Asset->Data.Parts[0].Cells.Add_GetRef(Copy);
	Added.Position = FIntVector(3, 1, 0);
	Asset->Data.Palette[0].Color = FLinearColor::Blue;
	Asset->Revision = FGuid::NewGuid();
	const TArray<uint8> After = SaveAndRead();
	TestTrue(TEXT("Edited thumbnail contains the blue authored surface"), CountPalettePixels(After, 0) > 16);
	AddInfo(FString::Printf(TEXT("Saved thumbnail byte counts and hashes: before %d/%08x, after %d/%08x"), Before.Num(), FCrc::MemCrc32(Before.GetData(), Before.Num()), After.Num(), FCrc::MemCrc32(After.GetData(), After.Num())));
	FObjectThumbnail Current;
	ThumbnailTools::RenderThumbnail(Asset, 256, 256, ThumbnailTools::EThumbnailTextureFlushMode::NeverFlush, nullptr, &Current);
	const TArray<uint8>& CurrentPixels = Current.GetUncompressedImageData();
	AddInfo(FString::Printf(TEXT("Current direct-render byte count and hash: %d/%08x"), CurrentPixels.Num(), FCrc::MemCrc32(CurrentPixels.GetData(), CurrentPixels.Num())));
	TestEqual(TEXT("The edited source persists a full thumbnail"), After.Num(), Before.Num());
	TestTrue(TEXT("The image read from disk reflects an immediate edit"), !After.IsEmpty() && After != Before);
	Asset->ThumbnailFraming.bUseCustomBounds = true;
	Asset->ThumbnailFraming.Center = VerifyMesh.Bounds.GetCenter();
	Asset->ThumbnailFraming.HalfExtent = FVector(Asset->Data.Parts[0].CellSizeCm * 0.55f);
	const TArray<uint8> Cropped = SaveAndRead();
	TestTrue(TEXT("A local focus box changes the saved framing without a voxel build"),
		Cropped.Num() == After.Num() && Cropped != After && CountPalettePixels(Cropped, 0) > 16 && !Asset->LastBuild.Id.IsValid());
	IFileManager::Get().Delete(*Filename, false, true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetThumbnailUndoTest, "WHFramework.VoxelAsset.Thumbnail.UndoRedo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetThumbnailUndoTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender() || !GEditor)
	{
		AddError(TEXT("This test requires a rendering editor."));
		return false;
	}
	const FString PackageName = TEXT("/Game/DataAssets/Voxel/Test/VA_ThumbnailUndo_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*PackageName);
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(Package, TEXT("VA_ThumbnailUndo"), RF_Transient | RF_Transactional);
	Asset->InitializeNewAsset();
	FVoxelAssetCell& Cell = Asset->Data.Parts[0].Cells.AddDefaulted_GetRef();
	Cell.Palette = Asset->Data.Palette[0].Id;
	int32 ThumbnailNotifications = 0;
	const FDelegateHandle Handle = UThumbnailManager::Get().GetOnThumbnailDirtied().AddLambda([&](FSoftObjectPath InPath)
	{
		if (InPath == FSoftObjectPath(Asset)) ++ThumbnailNotifications;
	});
	const auto Render = [Asset]() -> TArray<uint8>
	{
		FObjectThumbnail Thumbnail;
		ThumbnailTools::RenderThumbnail(Asset, 128, 128, ThumbnailTools::EThumbnailTextureFlushMode::NeverFlush, nullptr, &Thumbnail);
		return Thumbnail.GetUncompressedImageData();
	};
	const TArray<uint8> Before = Render();
	FVoxelAssetData Candidate = Asset->Data;
	FVoxelAssetCell& Added = Candidate.Parts[0].Cells.Add_GetRef(Cell);
	Added.Position = FIntVector(3, 1, 0);
	FString Error;
	const bool bCommitted = FVoxelAssetEditing::Commit(*Asset, Asset->Revision, Candidate, FText::FromString(TEXT("Thumbnail undo test")), Error);
	TestTrue(FString::Printf(TEXT("Source edit commits: %s"), *Error), bCommitted);
	const TArray<uint8> Edited = Render();
	const int32 NotificationsAfterEdit = ThumbnailNotifications;
	const bool bUndone = bCommitted && GEditor->UndoTransaction();
	TestTrue(TEXT("Source edit is undoable"), bUndone);
	TestEqual(TEXT("Undo restores the original cells"), Asset->Data.Parts[0].Cells.Num(), 1);
	TestTrue(TEXT("Undo invalidates the thumbnail"), ThumbnailNotifications > NotificationsAfterEdit);
	const TArray<uint8> Undone = Render();
	const int32 NotificationsAfterUndo = ThumbnailNotifications;
	const bool bRedone = bUndone && GEditor->RedoTransaction();
	TestTrue(TEXT("Source edit is redoable"), bRedone);
	TestEqual(TEXT("Redo restores the edited cells"), Asset->Data.Parts[0].Cells.Num(), 2);
	TestTrue(TEXT("Redo invalidates the thumbnail"), ThumbnailNotifications > NotificationsAfterUndo);
	const TArray<uint8> Redone = Render();
	TestTrue(TEXT("Edited thumbnail differs from the original"), !Before.IsEmpty() && Before != Edited);
	TestTrue(TEXT("Undo changes the rendered thumbnail"), !Undone.IsEmpty() && Undone != Edited);
	TestTrue(TEXT("Redo changes the rendered thumbnail"), !Redone.IsEmpty() && Redone != Undone);
	UThumbnailManager::Get().GetOnThumbnailDirtied().Remove(Handle);
	return true;
}
#endif
