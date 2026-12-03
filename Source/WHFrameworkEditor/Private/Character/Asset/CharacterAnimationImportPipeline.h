#pragma once

#include "InterchangePipelineBase.h"
#include "CharacterAnimationImportPipeline.generated.h"

UCLASS()
class UCharacterAnimationImportPipeline : public UInterchangePipelineBase
{
	GENERATED_BODY()

public:
	void SetReferenceRoot(FName Name, const FVector& Scale);

protected:
	virtual void ExecutePipeline(UInterchangeBaseNodeContainer* NodeContainer,
		const TArray<UInterchangeSourceData*>& Sources, const FString& ContentBasePath) override;

private:
	UPROPERTY()
	FName RootBone;

	UPROPERTY()
	FVector RootScale = FVector::OneVector;
};
