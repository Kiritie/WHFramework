#pragma once

#include "Framework/Docking/TabManager.h"

class FAdvancedPreviewScene;
class SWidget;

struct FAssetAuthoringWorkspaceTabs
{
	FName Outliner;
	FName Viewport;
	FName Timeline;
	FName Log;
	FName Asset;
	FName AI;
	FName Details;
	FName World;
};

TSharedRef<SWidget> MakeAssetAuthoringWorldSettings(const TSharedRef<FAdvancedPreviewScene>& PreviewScene);

inline TSharedRef<FTabManager::FLayout> MakeAssetAuthoringWorkspace(
	const TCHAR* InLayout, const FAssetAuthoringWorkspaceTabs& Tabs, bool bHasAssetPanel, bool bHasAIPanel)
{
	const auto ToolSettings = FTabManager::NewStack()->SetSizeCoefficient(0.55f)
		->AddTab(Tabs.Details, ETabState::OpenedTab)
		->SetForegroundTab(Tabs.Details);
	if (!Tabs.World.IsNone())
	{
		ToolSettings->AddTab(Tabs.World, ETabState::OpenedTab);
	}

	return FTabManager::NewLayout(InLayout)->AddArea(
		FTabManager::NewPrimaryArea()->SetOrientation(Orient_Vertical)
		->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Horizontal)
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.20f)
				->AddTab(Tabs.Outliner, ETabState::OpenedTab))
			->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.55f)
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.68f)
					->AddTab(Tabs.Viewport, ETabState::OpenedTab)->SetHideTabWell(true))
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.32f)
					->AddTab(Tabs.Timeline, ETabState::OpenedTab)
					->AddTab(Tabs.Log, ETabState::OpenedTab)
					->SetForegroundTab(Tabs.Timeline)))
			->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.25f)
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.45f)
					->AddTab(Tabs.Asset, bHasAssetPanel ? ETabState::OpenedTab : ETabState::ClosedTab)
					->AddTab(Tabs.AI, bHasAIPanel ? ETabState::OpenedTab : ETabState::ClosedTab)
					->SetForegroundTab(Tabs.Asset))
				->Split(ToolSettings))));
}
