#pragma once

#include "Misc/AssetCategoryPath.h"

namespace FrameworkAssetCategories
{
	inline FAssetCategoryPath Path(const FText& Category)
	{
		return FAssetCategoryPath(NSLOCTEXT("FrameworkAssetCategories", "Framework", "WHFramework")) / Category;
	}

	inline FText Character() { return NSLOCTEXT("FrameworkAssetCategories", "Character", "Character"); }
	inline FText Scene() { return NSLOCTEXT("FrameworkAssetCategories", "Scene", "Scene"); }
	inline FText Voxel() { return NSLOCTEXT("FrameworkAssetCategories", "Voxel", "Voxel"); }
	inline FText Flow() { return NSLOCTEXT("FrameworkAssetCategories", "Flow", "Flow"); }
	inline FText Interface() { return NSLOCTEXT("FrameworkAssetCategories", "Interface", "Interface"); }
	inline FText Modules() { return NSLOCTEXT("FrameworkAssetCategories", "Modules", "Modules"); }
}
