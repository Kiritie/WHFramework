#pragma once

#include "CoreMinimal.h"
#include "Features/IModularFeature.h"

/** Implementations must support concurrent requests and own all data they retain. */
class WHFRAMEWORK_API IVoxelTerrainWorkerOperation : public IModularFeature
{
public:
	static FName FeatureName();
	virtual FName OperationName() const = 0;
	virtual bool Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel) = 0;
};

class WHFRAMEWORK_API FVoxelTerrainWorkerProcess
{
public:
	static void Start();
	static void Stop();
	static bool IsConfigured();
	static bool Request(FName Operation, TConstArrayView<uint8> Input, TArray<uint8>& Output,
		FString& Error, const TAtomic<bool>* Cancel);
	static int32 Serve(const FString& Parameters);
};
