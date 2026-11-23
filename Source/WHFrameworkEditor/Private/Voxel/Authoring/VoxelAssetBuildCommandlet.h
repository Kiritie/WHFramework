#pragma once

#include "Commandlets/Commandlet.h"
#include "VoxelAssetBuildCommandlet.generated.h"

class FJsonObject;

UCLASS()
class UVoxelAssetBuildCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UVoxelAssetBuildCommandlet();
	virtual int32 Main(const FString& InParameters) override;

private:
	bool BuildOne(const TSharedRef<FJsonObject>& InOutEntry);
	bool WriteReport(const FString& InFilename, const TSharedRef<FJsonObject>& InReport, FString& OutError) const;
};
