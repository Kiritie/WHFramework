#include "Common/Asset/AssetBuildProductPlan.h"

#include "UObject/Package.h"

bool FAssetBuildProductPlan::ResolveReferences(TMap<UObject*, UObject*>& OutReferences, TArray<TStrongObjectPtr<UObject>>& OutKeepAlive, FString& OutError) const
{
	OutReferences.Reset();
	OutKeepAlive.Reset();
	OutError.Reset();
	if (!IsInGameThread())
	{
		OutError = TEXT("Build products must be resolved on the editor game thread.");
		return false;
	}
	TMap<UObject*, UObject*> References;
	TSet<UObject*> Destinations;
	TArray<TStrongObjectPtr<UObject>> KeepAlive;
	for (const FAssetBuildProductReplacement& Replacement : Replacements)
	{
		UObject* Staged = Replacement.Staged.TryLoad();
		UObject* Existing = Replacement.Existing.TryLoad();
		if (!Staged || !Existing || Staged == Existing || Staged->GetClass() != Existing->GetClass() ||
			Staged->GetOutermost()->IsDirty() || Existing->GetOutermost()->IsDirty() || References.Contains(Staged) ||
			Destinations.Contains(Existing) || Destinations.Contains(Staged) || References.Contains(Existing))
		{
			OutError = TEXT("A staged or existing build product is missing, dirty, ambiguous or has a different class: ") + Replacement.Staged.ToString();
			return false;
		}
		References.Add(Staged, Existing);
		Destinations.Add(Existing);
		KeepAlive.Emplace(Staged);
		KeepAlive.Emplace(Existing);
	}
	OutReferences = MoveTemp(References);
	OutKeepAlive = MoveTemp(KeepAlive);
	return true;
}
