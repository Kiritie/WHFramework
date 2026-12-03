#include "Voxel/Authoring/VoxelAssetCommands.h"

#include "InputCoreTypes.h"
#include "Styling/AppStyle.h"

#define LOCTEXT_NAMESPACE "VoxelAssetCommands"

FVoxelAssetCommands::FVoxelAssetCommands()
	: TCommands<FVoxelAssetCommands>(TEXT("VoxelAsset"), LOCTEXT("Context", "Voxel Asset Editor"), NAME_None, FAppStyle::GetAppStyleSetName())
{
}

FVoxelAssetCommands::~FVoxelAssetCommands()
{
}

void FVoxelAssetCommands::RegisterCommands()
{
	UI_COMMAND(Select, "Select", "Select meshes or cells in the viewport.", EUserInterfaceActionType::RadioButton, FInputChord(EKeys::Q));
	UI_COMMAND(Add, "Add", "Draw voxels and commit the stroke on release.", EUserInterfaceActionType::RadioButton, FInputChord(EKeys::B));
	UI_COMMAND(Erase, "Erase", "Remove voxels from the selected area.", EUserInterfaceActionType::RadioButton, FInputChord(EKeys::X));
	UI_COMMAND(Paint, "Paint", "Paint the selected mesh with a palette color.", EUserInterfaceActionType::RadioButton, FInputChord(EKeys::P));
	UI_COMMAND(Fill, "Fill", "Fill a connected region.", EUserInterfaceActionType::RadioButton, FInputChord());
	UI_COMMAND(Box, "Box", "Drag to define and create a box.", EUserInterfaceActionType::RadioButton, FInputChord());
	UI_COMMAND(Line, "Line", "Drag to define and create a voxel line.", EUserInterfaceActionType::RadioButton, FInputChord());
	UI_COMMAND(Weight, "Weight Paint", "Paint skin weights for the selected bone.", EUserInterfaceActionType::RadioButton, FInputChord());
	UI_COMMAND(Extrude, "Extrude", "Extrude the selection along the chosen direction.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(Connected, "Select Connected", "Select cells connected to the current cell.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(Mirror, "Mirror", "Mirror the selected mesh or cells using the tool settings.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(NewPart, "New Mesh", "Create a mesh with its own name, visibility, lock and binding.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(NewBone, "New Bone", "Create a bone under the selected parent.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(NewClip, "New Animation", "Create an editable animation from the reference pose.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(SetKey, "Set Key", "Key the current bone pose at the current frame.", EUserInterfaceActionType::Button, FInputChord(EKeys::K));
	UI_COMMAND(DeleteKey, "Delete Key", "Delete the current bone key at the current frame.", EUserInterfaceActionType::Button, FInputChord(EModifierKey::Shift, EKeys::K));
	UI_COMMAND(Play, "Play / Pause", "Play or pause the animation preview.", EUserInterfaceActionType::ToggleButton, FInputChord(EKeys::SpaceBar));
	UI_COMMAND(Validate, "Validate", "Validate the source, skeleton, animations and asset references.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(Bake, "Build", "Build game assets from the committed source.", EUserInterfaceActionType::Button, FInputChord());
	UI_COMMAND(Grid, "Grid", "Show the local editing grid and scale reference.", EUserInterfaceActionType::ToggleButton, FInputChord(EKeys::G));
	UI_COMMAND(Skeleton, "Skeleton", "Show the skeleton and current selection.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(Collision, "Collision", "Show collision, sockets and footprint references.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(SoloSelectedPart, "Show selected mesh only", "Hide all meshes except the selected mesh.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(ShowWeights, "Show Weights", "Display the selected bone's skin weights.", EUserInterfaceActionType::ToggleButton, FInputChord());
	UI_COMMAND(Focus, "Focus", "Frame the asset in the viewport.", EUserInterfaceActionType::Button, FInputChord(EKeys::F));
}

#undef LOCTEXT_NAMESPACE
