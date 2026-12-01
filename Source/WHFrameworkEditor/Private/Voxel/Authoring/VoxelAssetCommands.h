#pragma once

#include "CoreMinimal.h"
#include "Framework/Commands/Commands.h"

class FVoxelAssetCommands final : public TCommands<FVoxelAssetCommands>
{
public:
	FVoxelAssetCommands();
	virtual ~FVoxelAssetCommands() override;

	virtual void RegisterCommands() override;

public:
	TSharedPtr<FUICommandInfo> Select;
	TSharedPtr<FUICommandInfo> Add;
	TSharedPtr<FUICommandInfo> Erase;
	TSharedPtr<FUICommandInfo> Paint;
	TSharedPtr<FUICommandInfo> Fill;
	TSharedPtr<FUICommandInfo> Box;
	TSharedPtr<FUICommandInfo> Line;
	TSharedPtr<FUICommandInfo> Weight;
	TSharedPtr<FUICommandInfo> Extrude;
	TSharedPtr<FUICommandInfo> Connected;
	TSharedPtr<FUICommandInfo> Mirror;
	TSharedPtr<FUICommandInfo> NewPart;
	TSharedPtr<FUICommandInfo> NewBone;
	TSharedPtr<FUICommandInfo> NewClip;
	TSharedPtr<FUICommandInfo> SetKey;
	TSharedPtr<FUICommandInfo> DeleteKey;
	TSharedPtr<FUICommandInfo> Play;
	TSharedPtr<FUICommandInfo> Validate;
	TSharedPtr<FUICommandInfo> Bake;
	TSharedPtr<FUICommandInfo> Grid;
	TSharedPtr<FUICommandInfo> Skeleton;
	TSharedPtr<FUICommandInfo> Collision;
	TSharedPtr<FUICommandInfo> SoloSelectedPart;
	TSharedPtr<FUICommandInfo> ShowWeights;
	TSharedPtr<FUICommandInfo> Focus;
};
