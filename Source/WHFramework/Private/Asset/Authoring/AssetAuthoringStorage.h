#pragma once

#include "CoreMinimal.h"

namespace AssetAuthoringStorage
{
	void SerializeBlock(FArchive& Archive, TArray<uint8>& Raw);
}
