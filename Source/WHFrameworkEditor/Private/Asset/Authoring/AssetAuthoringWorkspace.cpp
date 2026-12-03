#include "Asset/Authoring/AssetAuthoringWorkspace.h"

#include "AdvancedPreviewSceneModule.h"
#include "Modules/ModuleManager.h"

TSharedRef<SWidget> MakeAssetAuthoringWorldSettings(const TSharedRef<FAdvancedPreviewScene>& PreviewScene)
{
	auto& Module = FModuleManager::LoadModuleChecked<FAdvancedPreviewSceneModule>(TEXT("AdvancedPreviewScene"));
	return Module.CreateAdvancedPreviewSceneSettingsWidget(PreviewScene);
}
