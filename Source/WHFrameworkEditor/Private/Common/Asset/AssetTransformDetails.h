#pragma once

#include "CoreMinimal.h"

class IDetailsView;

namespace AssetTransformDetails
{
	void Register(IDetailsView& View, TFunction<FTransform()> ReadParent);
}
