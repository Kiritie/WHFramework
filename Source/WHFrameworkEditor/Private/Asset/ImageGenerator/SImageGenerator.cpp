#include "Asset/ImageGenerator/SImageGenerator.h"

#include "AI/Generation/AIModelSettings.h"
#include "AI/Providers/OpenAI/OpenAIImageRequest.h"
#include "Asset/ImageGenerator/ImageGeneratorOutput.h"
#include "ContentBrowserModule.h"
#include "DesktopPlatformModule.h"
#include "Framework/Application/SlateApplication.h"
#include "IContentBrowserSingleton.h"
#include "IDesktopPlatform.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "SPrimaryButton.h"
#include "WebRequest/WebRequestManager.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ImageGenerator"

TWeakPtr<SWindow> SImageGenerator::Window;

void SImageGenerator::OpenWindow()
{
	if (const TSharedPtr<SWindow> Existing = Window.Pin())
	{
		Existing->BringToFront();
		return;
	}

	const TSharedRef<SWindow> NewWindow = MakeWindow(FArguments());
	Window = NewWindow;
	FSlateApplication::Get().AddWindow(NewWindow);
}

TSharedRef<SWindow> SImageGenerator::MakeWindow(const FArguments& InArgs)
{
	const TSharedRef<SImageGenerator> Panel = SArgumentNew(InArgs, SImageGenerator);
	const TSharedRef<SWindow> NewWindow = SNew(SWindow)
		.Title(LOCTEXT("Title", "Image Generator"))
		.ClientSize(FVector2D(720.0, InArgs._OnGeneratedTexture.IsBound() ? 520.0 : 650.0))
		.MinWidth(580.0f)
		.MinHeight(460.0f)
		[Panel];
	NewWindow->SetOnWindowClosed(FOnWindowClosed::CreateSP(Panel, &SImageGenerator::OnWindowClosed));
	return NewWindow;
}

void SImageGenerator::CloseWindow()
{
	if (const TSharedPtr<SWindow> Existing = Window.Pin())
	{
		CloseWindow(Existing.ToSharedRef());
	}
}

void SImageGenerator::CloseWindow(const TSharedRef<SWindow>& InWindow)
{
	StaticCastSharedRef<SImageGenerator>(InWindow->GetContent())->CancelRequest();
	InWindow->RequestDestroyWindow();
}

void SImageGenerator::Construct(const FArguments& InArgs)
{
	Directory = InArgs._Directory.IsEmpty()
		? FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("Assets/Textures/Generated")) : InArgs._Directory;
	bImportToUE = !InArgs._ContentPath.IsEmpty();
	ContentPath = bImportToUE ? InArgs._ContentPath : TEXT("/Game");
	Name = InArgs._Name;
	Options = InArgs._Options;
	OnGeneratedTexture = InArgs._OnGeneratedTexture;
	OnGeneratedImages = InArgs._OnGeneratedImages;
	Mode = InArgs._Mode;
	MaxOutputs = FMath::Max(2, InArgs._MaxOutputs);
	OutputCount = FMath::Clamp(InArgs._OutputCount, 2, MaxOutputs);
	Descriptions = InArgs._Descriptions;
	const bool bPublication = OnGeneratedTexture.IsBound();
	bFixedOutputs = bPublication || InArgs._FixedOutputs;
	const EVisibility ModeVisibility = bFixedOutputs ? EVisibility::Collapsed : EVisibility::Visible;
	auto Number = [](int32& Value, int32 Maximum, const FText& Label, const FText& Tooltip, int32 Minimum = 0)
	{
		return SNew(SNumericEntryBox<int32>)
			.Label()[SNew(STextBlock).Text(Label)]
			.ToolTipText(Tooltip)
			.Value_Lambda([&Value] { return TOptional<int32>(Value); })
			.MinValue(Minimum)
			.MaxValue(Maximum)
			.OnValueChanged_Lambda([&Value](int32 NewValue) { Value = NewValue; })
			.OnValueCommitted_Lambda([&Value](int32 NewValue, ETextCommit::Type) { Value = NewValue; });
	};

	ChildSlot
	.Padding(12.0f)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
		[SNew(STextBlock).Text(this, &SImageGenerator::GetModelLabel)]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[SNew(STextBlock).Text(LOCTEXT("Prompt", "Prompt"))]
		+ SVerticalBox::Slot().FillHeight(1.0f).Padding(0, 0, 0, 10)
		[
			SAssignNew(PromptBox, SMultiLineEditableTextBox)
			.Text(FText::FromString(InArgs._Prompt))
			.IsReadOnly_Lambda([this] { return !IsIdle(); })
			.AutoWrapText(true)
			.HintText(LOCTEXT("PromptHint", "Describe the image to generate"))
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SGridPanel)
			.IsEnabled(this, &SImageGenerator::IsIdle)
			.FillColumn(1, 1.0f)
			+ SGridPanel::Slot(0, 0).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[SNew(STextBlock).Text(LOCTEXT("ImageName", "Output Name"))]
			+ SGridPanel::Slot(1, 0).Padding(0, 3)
			[
				SNew(SEditableTextBox)
				.Text(FText::FromString(Name))
				.IsReadOnly(bPublication)
				.HintText(LOCTEXT("NameHint", "ImageName"))
				.OnTextChanged_Lambda([this](const FText& Text) { Name = Text.ToString(); })
			]
			+ SGridPanel::Slot(0, 1).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[SNew(STextBlock).Text(LOCTEXT("OutputFolder", "Output Path"))]
			+ SGridPanel::Slot(1, 1).Padding(0, 3)
			[
				SNew(SEditableTextBox)
				.Text_Lambda([this] { return FText::FromString(Directory); })
				.IsReadOnly(bPublication)
				.OnTextChanged_Lambda([this](const FText& Text) { Directory = Text.ToString(); })
			]
			+ SGridPanel::Slot(2, 1).Padding(6, 3, 0, 3)
			[
				SNew(SButton)
				.Text(LOCTEXT("Browse", "Browse…"))
				.Visibility(bPublication ? EVisibility::Collapsed : EVisibility::Visible)
				.OnClicked(this, &SImageGenerator::BrowseDirectory)
			]
			+ SGridPanel::Slot(0, 2).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[
				SNew(SCheckBox)
				.IsEnabled(!bPublication)
				.IsChecked_Lambda([this] { return bImportToUE ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bImportToUE = State == ECheckBoxState::Checked; })
				[SNew(STextBlock).Text(LOCTEXT("ImportToUE", "Import to UE"))]
			]
			+ SGridPanel::Slot(1, 2).Padding(0, 3)
			[
				SNew(SEditableTextBox)
				.Text_Lambda([this] { return FText::FromString(ContentPath); })
				.IsEnabled_Lambda([this] { return bImportToUE; })
				.IsReadOnly(bPublication)
				.HintText(LOCTEXT("ContentFolderHint", "Choose a UE content folder"))
				.OnTextChanged_Lambda([this](const FText& Text) { ContentPath = Text.ToString(); })
			]
			+ SGridPanel::Slot(2, 2).Padding(6, 3, 0, 3)
			[
				SAssignNew(ContentPathButton, SComboButton)
				.Visibility(bPublication ? EVisibility::Collapsed : EVisibility::Visible)
				.IsEnabled_Lambda([this] { return bImportToUE; })
				.OnGetMenuContent(this, &SImageGenerator::MakeContentPathPicker)
				.ButtonContent()
				[SNew(STextBlock).Text(LOCTEXT("ChooseContentFolder", "Choose"))]
			]
			+ SGridPanel::Slot(0, 3).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[SNew(STextBlock).Text(LOCTEXT("OutputSize", "Size per Image (px)"))]
			+ SGridPanel::Slot(1, 3).Padding(0, 3)
			[
				SNew(SHorizontalBox).IsEnabled(!bPublication)
				+ SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)
				[Number(Options.Size.X, 4096, LOCTEXT("Width", "W"), LOCTEXT("OutputWidth", "PNG width. Set both dimensions to 0 for model size."))]
				+ SHorizontalBox::Slot().FillWidth(1)
				[Number(Options.Size.Y, 4096, LOCTEXT("Height", "H"), LOCTEXT("OutputHeight", "PNG height. Set both dimensions to 0 for model size."))]
			]
			+ SGridPanel::Slot(0, 4).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[SNew(STextBlock).Text(LOCTEXT("Margin", "Minimum Margin (px)"))]
			+ SGridPanel::Slot(1, 4).Padding(0, 3)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 8, 0)
				[Number(Options.Margin, 2047, FText::GetEmpty(), LOCTEXT("MarginHelp", "Minimum transparent padding on each side."))]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this] { return Options.bTransparent ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { Options.bTransparent = State == ECheckBoxState::Checked; })
					[SNew(STextBlock).Text(LOCTEXT("Transparent", "Transparent Background"))]
				]
			]
			+ SGridPanel::Slot(0, 5).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[SNew(STextBlock).Text(LOCTEXT("TextureUsage", "Texture Usage"))]
			+ SGridPanel::Slot(1, 5).HAlign(HAlign_Left).Padding(0, 3)
			[
				SNew(SSegmentedControl<EImageGeneratorTextureUsage>)
				.IsEnabled_Lambda([this, bPublication] { return bImportToUE && !bPublication; })
				.Value_Lambda([this] { return Options.TextureUsage; })
				.OnValueChanged_Lambda([this](EImageGeneratorTextureUsage Usage) { Options.TextureUsage = Usage; })
				+ SSegmentedControl<EImageGeneratorTextureUsage>::Slot(EImageGeneratorTextureUsage::UI)
				.Text(LOCTEXT("TextureUsageUI", "UI"))
				.ToolTip(LOCTEXT("TextureUsageUIHelp", "UI color texture with uncompressed RGBA, no mipmaps, and no streaming."))
				+ SSegmentedControl<EImageGeneratorTextureUsage>::Slot(EImageGeneratorTextureUsage::World)
				.Text(LOCTEXT("TextureUsageWorld", "World"))
				.ToolTip(LOCTEXT("TextureUsageWorldHelp", "World color texture with default compression and texture-group mipmaps."))
			]
			+ SGridPanel::Slot(0, 6).VAlign(VAlign_Center).Padding(0, 3, 12, 3)
			[SNew(STextBlock).Text(LOCTEXT("OutputMode", "Output Mode")).Visibility(ModeVisibility)]
			+ SGridPanel::Slot(1, 6).HAlign(HAlign_Left).Padding(0, 3)
			[
				SNew(SHorizontalBox).Visibility(ModeVisibility)
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SSegmentedControl<EImageGeneratorMode>)
					.Value_Lambda([this] { return Mode; })
					.OnValueChanged_Lambda([this](EImageGeneratorMode InMode) { Mode = InMode; })
					+ SSegmentedControl<EImageGeneratorMode>::Slot(EImageGeneratorMode::Single).Text(LOCTEXT("Single", "Single"))
					+ SSegmentedControl<EImageGeneratorMode>::Slot(EImageGeneratorMode::Sheet).Text(LOCTEXT("Sheet", "Split Grid"))
					+ SSegmentedControl<EImageGeneratorMode>::Slot(EImageGeneratorMode::Independent).Text(LOCTEXT("Independent", "Independent"))
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
				[
					SNew(SBox).WidthOverride(120.0f)
					.Visibility_Lambda([this] { return Mode == EImageGeneratorMode::Single ? EVisibility::Collapsed : EVisibility::Visible; })
					[Number(OutputCount, MaxOutputs, LOCTEXT("ImageCount", "Count"), LOCTEXT("ImageCountHelp", "Number of separate images to save."), 2)]
				]
			]
			+ SGridPanel::Slot(0, 7).VAlign(VAlign_Top).Padding(0, 4, 12, 3)
			[
				SNew(STextBlock).Text(LOCTEXT("ImageDescriptions", "Per-image Notes"))
				.Visibility_Lambda([this] { return bFixedOutputs || Mode == EImageGeneratorMode::Single ? EVisibility::Collapsed : EVisibility::Visible; })
			]
			+ SGridPanel::Slot(1, 7).Padding(0, 3)
			[
				SNew(SBox).HeightOverride(62.0f)
				.Visibility_Lambda([this] { return bFixedOutputs || Mode == EImageGeneratorMode::Single ? EVisibility::Collapsed : EVisibility::Visible; })
				[
					SNew(SMultiLineEditableTextBox).Text(FText::FromString(Descriptions))
					.HintText(LOCTEXT("ImageDescriptionHint", "Optional. One image description per line, in output order."))
					.OnTextChanged_Lambda([this](const FText& Value) { Descriptions = Value.ToString(); })
				]
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 6)
		[
			SNew(STextBlock)
			.Text_Lambda([this] { return Status; })
			.AutoWrapText(true)
		]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
			[
				SNew(SButton)
				.Text(LOCTEXT("Cancel", "Cancel"))
				.Visibility_Lambda([this] { return IsIdle() ? EVisibility::Collapsed : EVisibility::Visible; })
				.OnClicked(this, &SImageGenerator::Cancel)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SPrimaryButton)
				.Text(LOCTEXT("Generate", "Generate"))
				.IsEnabled(this, &SImageGenerator::IsIdle)
				.OnClicked(this, &SImageGenerator::Generate)
			]
		]
	];
}

FReply SImageGenerator::BrowseDirectory()
{
	if (IDesktopPlatform* Desktop = FDesktopPlatformModule::Get())
	{
		FString Selected;
		const void* ParentHandle = FSlateApplication::Get().FindBestParentWindowHandleForDialogs(AsShared());
		if (Desktop->OpenDirectoryDialog(ParentHandle, LOCTEXT("SelectPngFolder", "Select Output Path").ToString(), Directory, Selected))
		{
			Directory = MoveTemp(Selected);
		}
	}
	return FReply::Handled();
}

TSharedRef<SWidget> SImageGenerator::MakeContentPathPicker()
{
	FPathPickerConfig Config;
	Config.DefaultPath = ContentPath;
	Config.bAllowReadOnlyFolders = false;
	Config.OnPathSelected = FOnPathSelected::CreateSP(this, &SImageGenerator::SelectContentPath);
	const FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser");
	return SNew(SBox)
		.WidthOverride(380.0f)
		.HeightOverride(340.0f)
		[ContentBrowser.Get().CreatePathPicker(Config)];
}

void SImageGenerator::SelectContentPath(const FString& InPath)
{
	ContentPath = InPath;
	ContentPathButton->SetIsOpen(false);
}

FText SImageGenerator::GetModelLabel() const
{
	const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Image);
	return Profile ? FText::Format(LOCTEXT("Model", "Model: {0}"), FText::FromString(Profile->Model)) :
		LOCTEXT("MissingModelLabel", "Select an image model in Project Settings > AI Model.");
}

#undef LOCTEXT_NAMESPACE
