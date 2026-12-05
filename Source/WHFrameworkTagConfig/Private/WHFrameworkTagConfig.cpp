#include "GameplayTagsManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

class FWHFrameworkTagConfigModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		// PreDefault 项目模块可能在框架启动前创建会读取插件标签的类默认对象。
		for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
		{
			if (!Plugin->CanContainContent() || Plugin->GetLoadedFrom() != EPluginLoadedFrom::Project) continue;

			const FString TagDirectory = Plugin->GetBaseDir() / TEXT("Config/Tags");
			if (FPaths::DirectoryExists(TagDirectory))
			{
				UGameplayTagsManager::Get().AddTagIniSearchPath(TagDirectory);
			}
		}
	}
};

IMPLEMENT_MODULE(FWHFrameworkTagConfigModule, WHFrameworkTagConfig)
