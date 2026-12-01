#pragma once

#include "CoreMinimal.h"
#include "VisualAssetData.generated.h"

class USceneComponent;
class AActor;
class UWorld;

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVisualAssetData
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	TObjectPtr<UObject> Asset = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FTransform RelativeTransform = FTransform::Identity;

	USceneComponent* Attach(AActor& Owner, USceneComponent& Parent, FName Point, bool bAutoActivate = true) const;
	void Play(UWorld& World, const FTransform& Origin) const;
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVisualAttachmentData
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FName Socket;

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FVector Scale = FVector::OneVector;

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	TArray<FVisualAssetData> Assets;

	void Attach(AActor& Owner, USceneComponent& Parent, TArray<USceneComponent*>& OutComponents, bool bAutoActivate = true, FVector OriginOffset = FVector::ZeroVector) const;
	void Play(UWorld& World, const FTransform& Origin) const;
};
