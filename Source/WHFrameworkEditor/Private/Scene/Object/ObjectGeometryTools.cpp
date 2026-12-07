#include "Scene/Object/ObjectGeometryTools.h"

#include "Common/Asset/AssetAuthoringMeshLOD.h"
#include "Common/Asset/AssetAuthoringPreviewScene.h"
#include "Common/Asset/AssetAuthoringToolPanels.h"
#include "Common/Asset/SAssetAuthoringDetailsPanel.h"
#include "Common/Asset/SAssetMeshLODViewport.h"
#include "AssetCompilingManager.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "IDetailsView.h"
#include "Misc/ScopedSlowTask.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "ObjectGeometryTools"

namespace
{
	class SObjectGeometryTools final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SObjectGeometryTools) {}
			SLATE_ARGUMENT(UObjectAsset*, Source)
			SLATE_ARGUMENT(TDelegate<void(const FAssetMeshLODSettings&)>, ApplyLOD)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args)
		{
			Asset = Args._Source;
			CommitLOD = Args._ApplyLOD;
			Options.Reset(NewObject<UObjectGeometryOptions>(GetTransientPackage()));
			Original = Asset->LOD;
			Options->LOD = Original;
			Details = SAssetAuthoringDetailsPanel::CreateLODSettingsView(*Options);

			SourceView = SNew(SAssetMeshLODViewport);
			Comparison = SNew(SAssetMeshLODComparison);
			SourceView->LinkCamera(Comparison->GetViewport());
			ChildSlot
			[
				SNew(SAssetAuthoringGeometryPanel)
				.Options(Details)
				.Source(AssetAuthoringPreviewScene::MakeViewportPanel(SourceView.ToSharedRef(),
					TAttribute<FText>::CreateLambda([this] { return SourceSummary; })))
				.Comparison(Comparison)
				.Actions(SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().Padding(2)
					[SNew(SButton).Text(LOCTEXT("Analyze", "Analyze")).OnClicked(this, &SObjectGeometryTools::Analyze)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(2)
					[SNew(SButton).Text(LOCTEXT("Generate", "Preview Draft LODs"))
						.IsEnabled_Lambda([this] { return CanGenerateDraft(); }).OnClicked(this, &SObjectGeometryTools::GenerateDraft)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(2)
					[SNew(SButton).Text(LOCTEXT("Inspect", "Inspect Built LODs"))
						.IsEnabled_Lambda([this] { return GetBuiltMesh().IsValid(); }).OnClicked(this, &SObjectGeometryTools::InspectBuild)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(2)
					[SNew(SButton).Text(LOCTEXT("OpenBuiltMesh", "Open Built Mesh"))
						.IsEnabled_Lambda([this] { return GEditor && GetBuiltMesh().IsValid(); }).OnClicked(this, &SObjectGeometryTools::OpenBuiltMesh)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(2)
					[SNew(SButton).Text(LOCTEXT("Discard", "Discard")).OnClicked(this, &SObjectGeometryTools::Discard)]
					+ SHorizontalBox::Slot().AutoWidth().Padding(2)
					[SNew(SButton).Text(LOCTEXT("Apply", "Apply LOD Settings")).IsEnabled(this, &SObjectGeometryTools::CanApply)
						.OnClicked(this, &SObjectGeometryTools::Apply)])
				.Status_Lambda([this] { return Status; })
			];
			Details->OnFinishedChangingProperties().AddSP(this, &SObjectGeometryTools::OnOptionsChanged);
			Analyze();
			if (GetBuiltMesh().IsValid()) InspectBuild();
		}

	private:
		FReply Analyze()
		{
			SourceStatic.Reset();
			SourceSkeletal.Reset();
			FString Error;
			if (UObjectAsset* Source = Asset.Get())
			{
				const bool bNeedsStatic = !Source->Data.Faces.IsEmpty() && (Source->Data.Bones.IsEmpty() ||
					Source->Data.Vertices.ContainsByPredicate([](const FCharacterSourceVertex& Vertex) { return Vertex.Weights.IsEmpty(); }));
				if (bNeedsStatic)
					SourceStatic.Reset(FObjectAssetEditorService::CreatePreviewStaticMesh(*Source, Error));
				else
					SourceSkeletal.Reset(FObjectAssetEditorService::CreatePreviewMesh(*Source, Error));
			}
			RefreshSource(MoveTemp(Error));
			return FReply::Handled();
		}

		void RefreshSource(FString Error = FString())
		{
			if (SourceSkeletal || SourceStatic)
			{
				const TArray<UObject*> Objects{SourceSkeletal ? static_cast<UObject*>(SourceSkeletal.Get()) : static_cast<UObject*>(SourceStatic.Get())};
				FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
			}
			SourceView->SetMesh(SourceStatic.Get(), SourceSkeletal.Get(), 0);
			ShowBase();
			SourceSummary = SAssetMeshLODComparison::FormatSourceStats(GetSourceMesh());
			if (!Error.IsEmpty()) Status = FText::FromString(Error);
			else if (!SourceSkeletal && !SourceStatic) Status = LOCTEXT("NoGeometry", "No source geometry to preview.");
			else if (!CanGenerateDraft()) Status = LOCTEXT("Unweighted", "Finish skinning to preview skeletal reduction.");
			else Status = LOCTEXT("DraftHint", "Preview Draft LODs uses the current settings. Inspect Built LODs opens the saved result for the whole object.");
		}

		UObject* GetSourceMesh() const
		{
			return SourceSkeletal ? static_cast<UObject*>(SourceSkeletal.Get()) : static_cast<UObject*>(SourceStatic.Get());
		}

		void ShowBase()
		{
			bShowingBuild = false;
			Comparison->SetMesh(GetSourceMesh(), LOCTEXT("CurrentSource", "Current Source"), 0, false);
		}

		bool CanGenerateDraft() const
		{
			const UObjectAsset* Source = Asset.Get();
			return Source && (SourceSkeletal.IsValid() || (SourceStatic.IsValid() && Source->Data.Bones.IsEmpty()));
		}

		FReply GenerateDraft()
		{
			if (!CanGenerateDraft()) return FReply::Handled();
			FString Error;
			const auto& LOD = Options->LOD;
			if (!AssetAuthoringMeshLOD::Validate(LOD.Levels, Error))
			{
				Status = FText::FromString(Error);
				return FReply::Handled();
			}
			if (LOD.Levels.IsEmpty())
			{
				ShowBase();
				Status = LOCTEXT("BaseOnly", "The draft contains only LOD 0.");
				return FReply::Handled();
			}
			FScopedSlowTask Work(1.f, LOCTEXT("Reduce", "Generating preview LODs"));
			Work.MakeDialogDelayed(0.5f);
			Work.EnterProgressFrame();
			TStrongObjectPtr<UObject> Candidate;
			if (SourceSkeletal)
			{
				USkeletalMesh* Mesh = DuplicateObject<USkeletalMesh>(SourceSkeletal.Get(), GetTransientPackage());
				if (Mesh && AssetAuthoringMeshLOD::Apply(*Mesh, LOD, Error))
				{
					Candidate.Reset(Mesh);
				}
			}
			else
			{
				Candidate.Reset(FObjectAssetEditorService::CreateDraftStaticMesh(*Asset.Get(), *SourceStatic, LOD, Error));
			}
			if (!Candidate)
			{
				ShowBase();
				Status = Error.IsEmpty() ? LOCTEXT("CandidateFailed", "Could not create the preview mesh.") : FText::FromString(Error);
				return FReply::Handled();
			}
			bShowingBuild = false;
			Comparison->SetMesh(Candidate.Get(), LOCTEXT("Draft", "Draft"), FMath::Max(1, Comparison->GetLevel()), false);
			Status = LOCTEXT("WholePreview", "Previewing draft LODs for the whole asset.");
			return FReply::Handled();
		}

		void OnOptionsChanged(const FPropertyChangedEvent&)
		{
			if (!bShowingBuild) ShowBase();
			Status = LOCTEXT("ChangedOptions", "LOD settings changed. Select Preview Draft LODs to see their result.");
		}

		FSoftObjectPath GetBuiltMesh() const
		{
			if (const UObjectAsset* Source = Asset.Get(); Source && Source->LastBuild.IsSavedFor(Source->Id))
			{
				const bool bStatic = !Source->Data.Vertices.IsEmpty() && Source->Data.Bones.IsEmpty();
				if (const FVoxelAssetProduct* Product = Source->LastBuild.FindProduct(Source->Id, bStatic ? TEXT("StaticMesh") : TEXT("SkeletalMesh")))
				{
					return Product->Asset;
				}
			}
			return {};
		}

		FReply InspectBuild()
		{
			UObject* Mesh = GetBuiltMesh().TryLoad();
			if (Mesh)
			{
				const TArray<UObject*> Objects{Mesh};
				FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
			}
			if (!Comparison->SetMesh(Mesh, LOCTEXT("LastBuild", "Last Build"), Comparison->GetLevel(), !GetSourceMesh()))
			{
				ShowBase();
				Status = LOCTEXT("MissingProduct", "The saved mesh has no readable render LODs.");
				return FReply::Handled();
			}
			bShowingBuild = true;
			Status = LOCTEXT("Inspecting", "Showing the current source and the last saved build of the whole object.");
			return FReply::Handled();
		}

		bool CanApply() const
		{
			return Asset.IsValid() && CommitLOD.IsBound() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
				Original.Levels != Options->LOD.Levels;
		}

		FReply OpenBuiltMesh()
		{
			UObject* Mesh = GetBuiltMesh().TryLoad();
			UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
			if (Mesh && Editors)
			{
				Editors->OpenEditorForAsset(Mesh);
			}
			else
			{
				Status = LOCTEXT("OpenFailed", "The saved mesh product could not be opened.");
			}
			return FReply::Handled();
		}

		FReply Apply()
		{
			if (!CanApply())
			{
				return FReply::Handled();
			}
			if (Asset->LOD.Levels != Original.Levels)
			{
				Status = LOCTEXT("StaleSettings", "LOD settings changed elsewhere. Discard this draft to reload the current settings.");
				return FReply::Handled();
			}
			FString Error;
			if (!AssetAuthoringMeshLOD::Validate(Options->LOD.Levels, Error))
			{
				Status = FText::FromString(Error);
				return FReply::Handled();
			}
			CommitLOD.Execute(Options->LOD);
			Original = Options->LOD;
			Status = LOCTEXT("Applied", "LOD settings applied to the source. Build to regenerate the mesh product.");
			return FReply::Handled();
		}

		FReply Discard()
		{
			if (Asset.IsValid())
			{
				Original = Asset->LOD;
				Options->LOD = Original;
				Details->ForceRefresh();
				if (!bShowingBuild) ShowBase();
				Status = LOCTEXT("Discarded", "LOD draft discarded.");
			}
			return FReply::Handled();
		}

		TWeakObjectPtr<UObjectAsset> Asset;
		TStrongObjectPtr<UObjectGeometryOptions> Options;
		TSharedPtr<IDetailsView> Details;
		TDelegate<void(const FAssetMeshLODSettings&)> CommitLOD;
		FAssetMeshLODSettings Original;
		TSharedPtr<SAssetMeshLODViewport> SourceView;
		TSharedPtr<SAssetMeshLODComparison> Comparison;
		TStrongObjectPtr<USkeletalMesh> SourceSkeletal;
		TStrongObjectPtr<UStaticMesh> SourceStatic;
		bool bShowingBuild = false;
		FText SourceSummary;
		FText Status;
	};
}

TSharedRef<SWidget> MakeObjectGeometryTools(UObjectAsset& Source,
	TDelegate<void(const FAssetMeshLODSettings&)> ApplyLOD)
{
	return SNew(SObjectGeometryTools).Source(&Source).ApplyLOD(MoveTemp(ApplyLOD));
}

#undef LOCTEXT_NAMESPACE
