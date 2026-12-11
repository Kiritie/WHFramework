#pragma once

#include "Common/Asset/SAssetAuthoringDetailsPanel.h"
#include "IDetailsView.h"
#include "Misc/AutomationTest.h"
#include "PropertyPath.h"

namespace AssetAnimationSettingsTest
{
	template<typename TAsset, typename TRegister>
	bool Check(FAutomationTestBase& Test, TRegister Register)
	{
		TStrongObjectPtr<TAsset> Asset(NewObject<TAsset>(GetTransientPackage()));
		const auto Details = SAssetAuthoringDetailsPanel::CreateDetailsView();
		Register(*Details, Asset.Get());
		for (const bool bRigged : {false, true, false})
		{
			Asset->Data.Bones.SetNum(bRigged ? 1 : 0);
			Details->SetObject(Asset.Get(), true);
			TSet<FName> Visible;
			for (const FPropertyPath& Path : Details->GetPropertiesInOrderDisplayed())
			{
				if (!Path.GetNumProperties()) continue;
				const FProperty* Property = Path.GetLeafMostProperty().Property.Get();
				if (!Property || (Property->GetFName() != TEXT("SourceIKRig") && Property->GetFName() != TEXT("MontageSlotGroups"))) continue;
				Visible.Add(Property->GetFName());
				Test.TestEqual(TEXT("Animation category"), Property->GetMetaData(TEXT("Category")), FString(TEXT("Animation")));
			}
			Test.TestEqual(TEXT("Source IK rig follows bones"), Visible.Contains(TEXT("SourceIKRig")), bRigged);
			Test.TestEqual(TEXT("Montage slots follow bones"), Visible.Contains(TEXT("MontageSlotGroups")), bRigged);
		}
		return !Test.HasAnyErrors();
	}
}
