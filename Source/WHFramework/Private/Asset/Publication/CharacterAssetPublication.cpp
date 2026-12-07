#include "Asset/Publication/CharacterAssetPublication.h"

#include "Containers/StringConv.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"

FString FAnimationAssetPublicationRetargetSource::GetOutputSuffix(const FSoftObjectPath& Source)
{
	FString Name = Source.GetAssetName();
	Name.RemoveFromStart(TEXT("A_"));
	return Name;
}

FName FAnimationAssetPublicationRetargetSource::MakeIdentity(const FSoftObjectPath& Source, const FString& RelativePath)
{
	const FString Destination = FPaths::Combine(RelativePath, GetOutputSuffix(Source)).ToLower();
	const FTCHARToUTF8 Bytes(*Destination);
	return FName(*(TEXT("Retarget_") + FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length())));
}

void FAnimationAssetPublicationRetargetOptions::MigrateAnimationSources(TArrayView<FAnimationAssetPublicationBinding*> Bindings)
{
	const auto Migrate = [this](FAnimationAssetPublicationSource& Source, FGuid& Clip,
		TSoftObjectPtr<UAnimationAsset>* Asset, FName& RetargetName)
	{
		const bool bAlreadySet = Source.Clip.IsValid() || !Source.Asset.IsNull() || !Source.Retarget.Source.IsNull();
		if (!bAlreadySet && !RetargetName.IsNone())
		{
			if (const FAnimationAssetPublicationRetargetSource* Entry = RetargetAnimations.FindByPredicate(
				[RetargetName](const FAnimationAssetPublicationRetargetSource& Candidate) { return Candidate.Name == RetargetName; }))
			{
				Source.Type = EAnimationAssetPublicationSourceType::Retarget;
				Source.Retarget = *Entry;
			}
		}
		else if (!bAlreadySet && Asset && !Asset->IsNull())
		{
			Source.Type = EAnimationAssetPublicationSourceType::Asset;
			Source.Asset = *Asset;
		}
		else if (!bAlreadySet && Clip.IsValid())
		{
			Source.Type = EAnimationAssetPublicationSourceType::Clip;
			Source.Clip = Clip;
		}
		if (Source.Clip.IsValid() || !Source.Asset.IsNull() || !Source.Retarget.Source.IsNull())
		{
			Clip.Invalidate();
			if (Asset) Asset->Reset();
			RetargetName = NAME_None;
		}
	};
	for (FAnimationAssetPublicationBinding* Entry : Bindings)
	{
		FAnimationAssetPublicationBinding& Binding = *Entry;
		Migrate(Binding.Source, Binding.Clip, &Binding.AnimationAsset, Binding.RetargetAnimation);
		for (FAnimationAssetPublicationBlendSample& Sample : Binding.BlendSamples)
			Migrate(Sample.Source, Sample.Clip, &Sample.AnimationAsset, Sample.RetargetAnimation);
	}
}

bool FAnimationAssetPublicationRetargetOptions::PrepareAnimationSources(TArrayView<FAnimationAssetPublicationBinding*> Bindings,
	TFunctionRef<bool(const FSoftObjectPath&, EAnimationAssetPublicationSourceType, FString&)> ValidateReference, FString& OutError)
{
	OutError.Reset();
	MigrateAnimationSources(Bindings);
	for (const FAnimationAssetPublicationBinding* Entry : Bindings)
	{
		const FAnimationAssetPublicationBinding& Binding = *Entry;
		if (!Binding.RetargetAnimation.IsNone() && Binding.Source.Retarget.Source.IsNull())
		{
			OutError = TEXT("A legacy animation binding refers to a missing retarget source.");
			return false;
		}
		for (const FAnimationAssetPublicationBlendSample& Sample : Binding.BlendSamples)
			if (!Sample.RetargetAnimation.IsNone() && Sample.Source.Retarget.Source.IsNull())
			{
				OutError = TEXT("A legacy blend sample refers to a missing retarget source.");
				return false;
			}
	}
	RetargetAnimations.Reset();
	const auto Prepare = [this, &ValidateReference, &OutError](const FAnimationAssetPublicationSource& Source, FGuid& Clip,
		TSoftObjectPtr<UAnimationAsset>* Asset, FName& RetargetName)
	{
		Clip.Invalidate();
		if (Asset) Asset->Reset();
		RetargetName = NAME_None;
		switch (Source.Type)
		{
		case EAnimationAssetPublicationSourceType::Clip:
			if (!Source.Clip.IsValid())
			{
				OutError = TEXT("Select an authored animation clip.");
				return false;
			}
			Clip = Source.Clip;
			return true;
		case EAnimationAssetPublicationSourceType::Asset:
			if (!Asset)
			{
				OutError = TEXT("Direct assets are not supported in this blend sample.");
				return false;
			}
			if (Source.Asset.IsNull())
			{
				OutError = TEXT("Select an existing animation asset.");
				return false;
			}
			if (!ValidateReference(Source.Asset.ToSoftObjectPath(), Source.Type, OutError)) return false;
			*Asset = Source.Asset;
			return true;
		case EAnimationAssetPublicationSourceType::Retarget:
		{
			FAnimationAssetPublicationRetargetSource Entry = Source.Retarget;
			if (Entry.Source.IsNull())
			{
				OutError = TEXT("Select a source animation for retargeting.");
				return false;
			}
			if (FAnimationAssetPublicationRetargetSource::GetOutputSuffix(Entry.Source.ToSoftObjectPath()).IsEmpty())
			{
				OutError = TEXT("The retarget source must have a nonempty animation name after its A_ prefix.");
				return false;
			}
			if (!ValidateReference(Entry.Source.ToSoftObjectPath(), Source.Type, OutError)) return false;
			Entry.Name = FAnimationAssetPublicationRetargetSource::MakeIdentity(Entry.Source.ToSoftObjectPath(), Entry.RelativePath);
			const FAnimationAssetPublicationRetargetSource* Existing = RetargetAnimations.FindByPredicate(
				[&Entry](const FAnimationAssetPublicationRetargetSource& Candidate) { return Candidate.Name == Entry.Name; });
			if (!FMath::IsFinite(Entry.PelvisHeightOffset))
			{
				OutError = TEXT("The retarget pelvis height offset must be finite.");
				return false;
			}
			if (Existing && (Existing->Source != Entry.Source || Existing->IKChains != Entry.IKChains || Existing->PelvisHeightOffset != Entry.PelvisHeightOffset || Existing->PelvisFrameOffsets != Entry.PelvisFrameOffsets))
			{
				OutError = FString::Printf(TEXT("Retarget animations %s and %s share the output name '%s' in '%s' but use different settings."),
					*Existing->Source.ToString(), *Entry.Source.ToString(), *FAnimationAssetPublicationRetargetSource::GetOutputSuffix(Entry.Source.ToSoftObjectPath()), *Entry.RelativePath);
				return false;
			}
			if (!Existing) RetargetAnimations.Add(Entry);
			RetargetName = Entry.Name;
			return true;
		}
		default:
			OutError = TEXT("Unsupported animation source type.");
			return false;
		}
	};
	for (FAnimationAssetPublicationBinding* Entry : Bindings)
	{
		FAnimationAssetPublicationBinding& Binding = *Entry;
		if (Binding.BlendSamples.IsEmpty() && !Prepare(Binding.Source, Binding.Clip, &Binding.AnimationAsset, Binding.RetargetAnimation)) return false;
		if (!Binding.BlendSamples.IsEmpty())
		{
			Binding.Clip.Invalidate();
			Binding.AnimationAsset.Reset();
			Binding.RetargetAnimation = NAME_None;
		}
		for (FAnimationAssetPublicationBlendSample& Sample : Binding.BlendSamples)
			if (!Prepare(Sample.Source, Sample.Clip, &Sample.AnimationAsset, Sample.RetargetAnimation)) return false;
	}
	return true;
}
