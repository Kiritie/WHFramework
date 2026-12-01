#include "Animation/TestingAnimationObservation.h"

#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "Animation/AnimNode_RelevantAssetPlayerBase.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "UObject/UnrealType.h"

TArray<TSharedPtr<FJsonValue>> FTestingAnimationObservation::Capture(USkeletalMeshComponent* Mesh)
{
	TArray<TSharedPtr<FJsonValue>> AnimationInstances;
	if (IsValid(Mesh))
	{
		Mesh->HandleExistingParallelEvaluationTask(true, true);
		TArray<UAnimInstance*> Instances;
		if (UAnimInstance* MainInstance = Mesh->GetAnimInstance()) Instances.Add(MainInstance);
		Instances.Append(static_cast<const USkeletalMeshComponent*>(Mesh)->GetLinkedAnimInstances());
		for (const UAnimInstance* Instance : Instances)
		{
			if (!Instance) continue;
			const TSharedRef<FJsonObject> Animation = MakeShared<FJsonObject>();
			Animation->SetStringField(TEXT("instance"), Instance->GetPathName());
			TArray<TSharedPtr<FJsonValue>> Montages;
			for (const FAnimMontageInstance* Montage : Instance->MontageInstances)
			{
				if (!Montage || !Montage->Montage) continue;
				const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
				Item->SetStringField(TEXT("asset"), Montage->Montage->GetPathName());
				Item->SetNumberField(TEXT("position"), Montage->GetPosition());
				Item->SetNumberField(TEXT("weight"), Montage->GetWeight());
				Item->SetNumberField(TEXT("playRate"), Montage->GetPlayRate());
				Item->SetBoolField(TEXT("playing"), Montage->IsPlaying());
				Montages.Add(MakeShared<FJsonValueObject>(Item));
			}
			Animation->SetArrayField(TEXT("montages"), Montages);
			TArray<TSharedPtr<FJsonValue>> Players;
			if (const IAnimClassInterface* AnimClass = IAnimClassInterface::GetFromClass(Instance->GetClass()))
			{
				for (const FStructProperty* Property : AnimClass->GetAnimNodeProperties())
				{
					if (!Property || !Property->Struct->IsChildOf(FAnimNode_AssetPlayerRelevancyBase::StaticStruct())) continue;
					const FAnimNode_AssetPlayerRelevancyBase* Node = Property->ContainerPtrToValuePtr<FAnimNode_AssetPlayerRelevancyBase>(Instance);
					if (!Node->GetAnimAsset() || Node->GetCachedBlendWeight() <= ZERO_ANIMWEIGHT_THRESH) continue;
					const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
					Item->SetStringField(TEXT("node"), Property->GetName());
					Item->SetStringField(TEXT("asset"), Node->GetAnimAsset()->GetPathName());
					Item->SetNumberField(TEXT("position"), Node->GetCurrentAssetTime());
					Item->SetNumberField(TEXT("weight"), Node->GetCachedBlendWeight());
					Item->SetBoolField(TEXT("looping"), Node->IsLooping());
					Players.Add(MakeShared<FJsonValueObject>(Item));
				}
			}
			Animation->SetArrayField(TEXT("graphPlayers"), Players);
			AnimationInstances.Add(MakeShared<FJsonValueObject>(Animation));
		}
	}
	return AnimationInstances;
}
