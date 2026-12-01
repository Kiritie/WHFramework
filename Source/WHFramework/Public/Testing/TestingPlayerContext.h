#pragma once

#include "CoreMinimal.h"

class APlayerController;
class FJsonObject;

/** 供测试接入方发现正在运行的本地玩家。 */
struct WHFRAMEWORK_API FTestingPlayerContext
{
	static TSharedRef<FJsonObject> DescribePlayers();
	static APlayerController* ResolveController(const FString& PlayerContext);
	static FString DescribeInvalidContext();
	static FString DescribeError(const FString& Error);
	static TSharedRef<FJsonObject> MakeSnapshot(const APlayerController& Controller);
	static void SetSnapshotContext(const APlayerController& Controller, FJsonObject& Result);
	static FString Serialize(const TSharedRef<FJsonObject>& Result);

private:
	static TArray<APlayerController*> GetLocalControllers();
	static FString MakeContextId(const APlayerController& Controller);
};
