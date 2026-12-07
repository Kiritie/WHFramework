#include "Scene/Object/Generation/SObjectGenerationPanel.h"

#include "AI/Generation/AIModelCredential.h"

#include "Algo/AnyOf.h"
#include "Common/Asset/AssetDesignImages.h"
#include "Common/Asset/SAssetAuthoringAIPanel.h"
#include "Asset/ImageGenerator/SImageGenerator.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "IDetailsView.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/TransactionObjectEvent.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ObjectGenerationPanel"

namespace DesignImages = UE::WHFramework::AssetDesignImages;

namespace
{
	constexpr float ObjectTripoPollInterval = 3.0f;
	constexpr double ObjectTripoPollDuration = 15.0 * 60.0;
	constexpr int32 ObjectTripoImageLimit = 20 * 1000 * 1000;

	bool ObjectIsStudio(const FAIModelProfile& Profile)
	{
		return Profile.GetRequestAdapter() == TEXT("TripoStudioMCP");
	}

	bool ObjectSupportsDetailedTexture(const FAIModelProfile* Profile)
	{
		if (!Profile || (!ObjectIsStudio(*Profile) && Profile->GetRequestAdapter() != TEXT("Tripo")))
		{
			return false;
		}
		const FString Model = Profile->Model.TrimStartAndEnd();
		return Model.StartsWith(TEXT("v3.")) || Model.StartsWith(TEXT("P1-")) || Model.StartsWith(TEXT("P2-")) ||
			(ObjectIsStudio(*Profile) && Model.StartsWith(TEXT("Nexus-")));
	}

	const TCHAR* ObjectGetExportOrientation(EObjectGenerationOrientation Orientation)
	{
		switch (Orientation)
		{
		case EObjectGenerationOrientation::PositiveX: return TEXT("+x");
		case EObjectGenerationOrientation::NegativeX: return TEXT("-x");
		case EObjectGenerationOrientation::PositiveY: return TEXT("+y");
		case EObjectGenerationOrientation::NegativeY: return TEXT("-y");
		default: return nullptr;
		}
	}

	using FObjectDesignView = DesignImages::TDirection<FObjectGenerationSettings>;
	const auto& ObjectDesignViews = DesignImages::Directions<FObjectGenerationSettings>;

	bool ObjectIsTripoGlb(const TArray<uint8>& Bytes)
	{
		if (Bytes.Num() < 20 || Bytes[0] != 'g' || Bytes[1] != 'l' || Bytes[2] != 'T' || Bytes[3] != 'F')
		{
			return false;
		}
		const auto ReadUint32 = [&Bytes](int32 Offset)
		{
			return uint32(Bytes[Offset]) | (uint32(Bytes[Offset + 1]) << 8) |
				(uint32(Bytes[Offset + 2]) << 16) | (uint32(Bytes[Offset + 3]) << 24);
		};
		return ReadUint32(4) == 2 && ReadUint32(8) == uint32(Bytes.Num());
	}
}

void SObjectGenerationPanel::Construct(const FArguments& InArgs)
{
	SourceAsset = InArgs._SourceAsset;
	CanGenerate = InArgs._CanGenerate;
	PreviewModel = InArgs._PreviewModel;
	ApplyModel = InArgs._ApplyModel;
	DiscardModel = InArgs._DiscardModel;
	Status = LOCTEXT("InitialStatus", "Generate a 3D model, review it in the viewport, then apply it to this object asset.");
	const TSharedRef<SMultiLineEditableTextBox> Prompt = SAssignNew(Description, SMultiLineEditableTextBox)
		.HintText(LOCTEXT("PromptHint", "Describe the object or creature to generate"))
		.AutoWrapText(true)
		.Text_Lambda([this]
		{
			const UObjectAsset* Source = SourceAsset.Get();
			return Source ? FText::FromString(Source->GenerationSettings.Prompt) : FText::GetEmpty();
		})
		.OnTextCommitted_Lambda([this](const FText& InText, ETextCommit::Type InCommit)
		{
			UObjectAsset* Source = SourceAsset.Get();
			if (!Source || !CanEditDesign() || InCommit == ETextCommit::OnCleared) return;
			const FString NewPrompt = InText.ToString();
			if (Source->GenerationSettings.Prompt != NewPrompt)
			{
				const FScopedTransaction Transaction(LOCTEXT("EditDesignPrompt", "Edit Object Generation Description"));
				Source->SetFlags(RF_Transactional);
				Source->Modify();
				Source->GenerationSettings.Prompt = NewPrompt;
			}
		})
		.IsReadOnly_Lambda([this] { return !CanEditDesign(); });
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.bAllowSearch = false;
	DetailsArgs.bHideSelectionTip = true;
	DetailsArgs.bShowHeaders = false;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	const TSharedRef<IDetailsView> Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailsArgs);
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& InRow)
	{
		const FProperty& Root = InRow.ParentProperties.IsEmpty() ? InRow.Property : *InRow.ParentProperties.Last();
		return Root.GetFName() == GET_MEMBER_NAME_CHECKED(UObjectAsset, GenerationSettings);
	}));
	Details->SetObject(SourceAsset.Get());
	Details->SetRootExpansionStates(true, false);
	const TSharedRef<SWrapBox> Previews = SNew(SWrapBox).UseAllottedSize(true);
	RefreshDesignPreviews(*Previews);
	const TWeakPtr<SWrapBox> WeakPreviews(Previews);
	Details->OnFinishedChangingProperties().AddSPLambda(this, [this, WeakPreviews](const FPropertyChangedEvent&)
	{
		if (const TSharedPtr<SWrapBox> View = WeakPreviews.Pin()) RefreshDesignPreviews(*View);
	});
	FCoreUObjectDelegates::OnObjectTransacted.AddSPLambda(this, [this, WeakPreviews](UObject* InObject, const FTransactionObjectEvent& InEvent)
	{
		if (InObject == SourceAsset.Get() && InEvent.GetEventType() == ETransactionObjectEventType::UndoRedo)
		{
			if (const TSharedPtr<SWrapBox> View = WeakPreviews.Pin()) RefreshDesignPreviews(*View);
		}
	});
	const TSharedRef<SWrapBox> Actions = SAssetAuthoringAIPanel::MakeActions();
	Actions->AddSlot()
	[
		SNew(SButton)
		.Visibility_Lambda([this] { return bBusy || !PreviewFilename.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
		.Text_Lambda([this]
		{
			return TaskId.IsEmpty() ? LOCTEXT("Generate", "Generate") : LOCTEXT("Resume", "Resume");
		})
		.IsEnabled_Lambda([this]
		{
			const UObjectAsset* Source = SourceAsset.Get();
			return !bBusy && Source && CanGenerate && CanGenerate() &&
				(!TaskId.IsEmpty() || !Description->GetText().ToString().TrimStartAndEnd().IsEmpty() ||
				 Algo::AnyOf(ObjectDesignViews, [Source](const FObjectDesignView& View)
				{
					return !(Source->GenerationSettings.*View.Path).FilePath.IsEmpty();
				}));
		})
		.OnClicked(this, &SObjectGenerationPanel::GenerateOrResume)
	];
	Actions->AddSlot()
	[
		SNew(SButton).Text(LOCTEXT("Cancel", "Cancel"))
		.Visibility_Lambda([this] { return bBusy || !TaskId.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
		.ToolTipText(LOCTEXT("CancelHelp", "Stop this request in Unreal. A task already submitted to Tripo may continue on the server."))
		.OnClicked(this, &SObjectGenerationPanel::Cancel)
	];
	Actions->AddSlot()
	[
		SNew(SButton).Text(LOCTEXT("Apply", "Apply Changes"))
		.Visibility_Lambda([this] { return PreviewFilename.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
		.IsEnabled_Lambda([this] { return CanGenerate && CanGenerate() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor; })
		.OnClicked(this, &SObjectGenerationPanel::Apply)
	];
	Actions->AddSlot()
	[
		SNew(SButton).Text(LOCTEXT("Discard", "Discard"))
		.Visibility_Lambda([this] { return PreviewFilename.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
		.OnClicked(this, &SObjectGenerationPanel::Discard)
	];
	ChildSlot
	[
		SNew(SAssetAuthoringAIPanel)
		.Options()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SAssetAuthoringAIPanel::MakeDesignSection(
					SNew(SVerticalBox)
					.IsEnabled(this, &SObjectGenerationPanel::CanEditDesign)
					+ SVerticalBox::Slot().AutoHeight()[Details]
					+ SVerticalBox::Slot().AutoHeight()[Previews]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left).Padding(4)
					[
						SNew(SButton)
						.Text(LOCTEXT("GenerateDesignImages", "Generate Images…"))
						.ToolTipText(LOCTEXT("GenerateDesignHelp", "Generate design images in front, left, right, back order."))
						.OnClicked(this, &SObjectGenerationPanel::OpenDesignGenerator, TWeakPtr<IDetailsView>(Details), WeakPreviews)
					])
			]
			+ SVerticalBox::Slot().AutoHeight()[MakeModelSettings()]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(STextBlock).AutoWrapText(true).Text_Lambda([]
				{
					const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Geometry);
					return !Profile || Profile->Model.TrimStartAndEnd().IsEmpty()
						? LOCTEXT("MissingModel", "Choose a geometry model profile in Project Settings > AI Model.")
						: FText::Format(LOCTEXT("RequestOptions", "Geometry model: {0} / {1}"),
							FText::FromName(Profile->Id), FText::FromString(Profile->Model));
				})
			]
		]
		.Prompt()[Prompt]
		.Actions()[Actions]
		.AfterActions()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this] { return Status; })]
		]
	];
}

SObjectGenerationPanel::~SObjectGenerationPanel()
{
	StopProcessing();
	if (!PreviewFilename.IsEmpty())
	{
		IFileManager::Get().Delete(*PreviewFilename, false, true);
	}
}

bool SObjectGenerationPanel::CanEditDesign() const
{
	return SourceAsset.IsValid() && !bBusy && TaskId.IsEmpty() && PreviewFilename.IsEmpty() &&
		GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor;
}

void SObjectGenerationPanel::EditModelSettings(TFunctionRef<void(FObjectGenerationSettings&)> Edit)
{
	UObjectAsset* Source = SourceAsset.Get();
	if (!Source || !CanEditDesign()) return;
	FObjectGenerationSettings Settings = Source->GenerationSettings;
	Edit(Settings);
	const FObjectGenerationSettings& Current = Source->GenerationSettings;
	if (Settings.Material == Current.Material && Settings.bUseFaceLimit == Current.bUseFaceLimit &&
		Settings.FaceLimit == Current.FaceLimit && Settings.TextureQuality == Current.TextureQuality &&
		Settings.Orientation == Current.Orientation && Settings.Size == Current.Size && Settings.TargetHeightCm == Current.TargetHeightCm)
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("Edit3DSettings", "Edit Object 3D Generation Settings"));
	Source->SetFlags(RF_Transactional);
	Source->Modify();
	Source->GenerationSettings = MoveTemp(Settings);
}

TSharedRef<SWidget> SObjectGenerationPanel::MakeModelSettings()
{
	const auto Read = [this]() -> const FObjectGenerationSettings&
	{
		static const FObjectGenerationSettings Defaults;
		const UObjectAsset* Source = SourceAsset.Get();
		return Source ? Source->GenerationSettings : Defaults;
	};
	const auto SupportsDetailed = []
	{
		return ObjectSupportsDetailedTexture(GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Geometry));
	};
	const auto FaceModeLabel = [](bool bCustom)
	{
		return bCustom ? LOCTEXT("CustomFaceLimit", "Custom Limit") : LOCTEXT("AutoFaceLimit", "Automatic");
	};
	const auto EnumOption = [this, Read]<typename T>(T FObjectGenerationSettings::* Setting)
	{
		const UEnum* Enum = StaticEnum<T>();
		return SNew(SComboButton)
			.ButtonContent()[SNew(STextBlock).Text_Lambda([Read, Setting, Enum]
			{
				return Enum->GetDisplayNameTextByValue(static_cast<int64>(Read().*Setting));
			})]
			.OnGetMenuContent_Lambda([this, Setting, Enum]
			{
				FMenuBuilder Menu(true, nullptr);
				for (int32 Index = 0; Index < Enum->NumEnums() - 1; ++Index)
				{
					const T Value = static_cast<T>(Enum->GetValueByIndex(Index));
					Menu.AddMenuEntry(Enum->GetDisplayNameTextByIndex(Index), FText::GetEmpty(), FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([this, Setting, Value]
						{
							EditModelSettings([Setting, Value](FObjectGenerationSettings& Settings) { Settings.*Setting = Value; });
						})));
				}
				return Menu.MakeWidget();
			});
	};
	return SAssetAuthoringAIPanel::MakeModuleSection(
			SNew(SGridPanel)
			.IsEnabled(this, &SObjectGenerationPanel::CanEditDesign)
			.FillColumn(1, 1.0f)
			+ SGridPanel::Slot(0, 0).Padding(4)[SNew(STextBlock).Text(LOCTEXT("MaterialOutput", "Material Output"))]
			+ SGridPanel::Slot(1, 0).Padding(4)
			[
				EnumOption(&FObjectGenerationSettings::Material)
			]
			+ SGridPanel::Slot(0, 1).Padding(4)[SNew(STextBlock).Text(LOCTEXT("FaceLimit", "Face Limit"))]
			+ SGridPanel::Slot(1, 1).Padding(4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1)
				[
					SNew(SComboButton)
					.ButtonContent()[SNew(STextBlock).Text_Lambda([Read, FaceModeLabel] { return FaceModeLabel(Read().bUseFaceLimit); })]
					.OnGetMenuContent_Lambda([this, FaceModeLabel]
					{
						FMenuBuilder Menu(true, nullptr);
						for (const bool bCustom : {false, true})
						{
							Menu.AddMenuEntry(FaceModeLabel(bCustom), FText::GetEmpty(), FSlateIcon(),
								FUIAction(FExecuteAction::CreateLambda([this, bCustom]
								{
									EditModelSettings([bCustom](FObjectGenerationSettings& Settings) { Settings.bUseFaceLimit = bCustom; });
								})));
						}
						return Menu.MakeWidget();
					})
				]
				+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0, 0, 0)
				[
					SNew(SNumericEntryBox<int32>)
					.Visibility_Lambda([Read] { return Read().bUseFaceLimit ? EVisibility::Visible : EVisibility::Collapsed; })
					.MinValue(1)
					.Value_Lambda([Read]() -> TOptional<int32> { return Read().FaceLimit; })
					.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type Commit)
					{
						if (Commit != ETextCommit::OnCleared)
						{
							EditModelSettings([Value](FObjectGenerationSettings& Settings) { Settings.FaceLimit = FMath::Max(1, Value); });
						}
					})
				]
			]
			+ SGridPanel::Slot(0, 2).Padding(4)[SNew(STextBlock).Text(LOCTEXT("TextureQuality", "Texture Quality"))]
			+ SGridPanel::Slot(1, 2).Padding(4)
			[
				SNew(SComboButton)
				.IsEnabled_Lambda([Read] { return Read().Material != EObjectGenerationMaterial::MeshOnly; })
				.ButtonContent()[SNew(STextBlock).Text_Lambda([Read, SupportsDetailed]
				{
					const EObjectGenerationTextureQuality Quality = SupportsDetailed() ?
						Read().TextureQuality : EObjectGenerationTextureQuality::Standard;
					return StaticEnum<EObjectGenerationTextureQuality>()->GetDisplayNameTextByValue(static_cast<int64>(Quality));
				})]
				.OnGetMenuContent_Lambda([this, SupportsDetailed]
				{
					FMenuBuilder Menu(true, nullptr);
					for (const EObjectGenerationTextureQuality Value : {EObjectGenerationTextureQuality::Standard,
						EObjectGenerationTextureQuality::Detailed})
					{
						if (Value == EObjectGenerationTextureQuality::Detailed && !SupportsDetailed()) continue;
						Menu.AddMenuEntry(StaticEnum<EObjectGenerationTextureQuality>()->GetDisplayNameTextByValue(static_cast<int64>(Value)),
							FText::GetEmpty(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Value]
							{
								EditModelSettings([Value](FObjectGenerationSettings& Settings) { Settings.TextureQuality = Value; });
							})));
					}
					return Menu.MakeWidget();
				})
			]
			+ SGridPanel::Slot(0, 3).Padding(4)[SNew(STextBlock).Text(LOCTEXT("Orientation", "Forward Axis"))]
			+ SGridPanel::Slot(1, 3).Padding(4)[EnumOption(&FObjectGenerationSettings::Orientation)]
			+ SGridPanel::Slot(0, 4).Padding(4)[SNew(STextBlock).Text(LOCTEXT("Size", "Size"))]
			+ SGridPanel::Slot(1, 4).Padding(4)[EnumOption(&FObjectGenerationSettings::Size)]
			+ SGridPanel::Slot(0, 5).Padding(4)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("HeightCm", "Height (cm)"))
				.Visibility_Lambda([Read] { return Read().Size == EObjectGenerationSize::TargetHeight ? EVisibility::Visible : EVisibility::Collapsed; })
			]
			+ SGridPanel::Slot(1, 5).Padding(4)
			[
				SNew(SNumericEntryBox<float>)
				.Visibility_Lambda([Read] { return Read().Size == EObjectGenerationSize::TargetHeight ? EVisibility::Visible : EVisibility::Collapsed; })
				.MinValue(1.f)
				.Value_Lambda([Read]() -> TOptional<float> { return Read().TargetHeightCm; })
				.OnValueCommitted_Lambda([this](float Value, ETextCommit::Type Commit)
				{
					if (Commit != ETextCommit::OnCleared && FMath::IsFinite(Value))
					{
						EditModelSettings([Value](FObjectGenerationSettings& Settings) { Settings.TargetHeightCm = FMath::Max(1.f, Value); });
					}
				})
			]
		);
}

void SObjectGenerationPanel::RefreshDesignPreviews(SWrapBox& InPreviews) const
{
	InPreviews.ClearChildren();
	if (const UObjectAsset* Source = SourceAsset.Get())
	{
		for (const FObjectDesignView& View : ObjectDesignViews)
		{
			SAssetAuthoringAIPanel::AddReferencePreview(InPreviews, (Source->GenerationSettings.*View.Path).FilePath, View.Label);
		}
	}
}

FReply SObjectGenerationPanel::OpenDesignGenerator(TWeakPtr<IDetailsView> InDetails, TWeakPtr<SWrapBox> InPreviews)
{
	const UObjectAsset* Source = SourceAsset.Get();
	if (!Source || !CanEditDesign()) return FReply::Handled();
	const TWeakPtr<SObjectGenerationPanel> WeakPanel = SharedThis(this);
	const TArray<FString> OriginalPaths = DesignImages::GetPaths(Source->GenerationSettings);
	FString Name = Source->GetName();
	Name.RemoveFromStart(TEXT("OA_"));
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("Assets/Textures/Object") / Name / TEXT("Design/Generated"));
	FImageGeneratorOptions ImageOptions;
	ImageOptions.Size = FIntPoint(1024, 1536);
	const TSharedRef<SWindow> Window = SImageGenerator::MakeWindow(SImageGenerator::FArguments()
		.Prompt(Description->GetText().ToString())
		.Name(Name + TEXT("_Design"))
		.Directory(Directory)
		.Options(ImageOptions)
		.Mode(EImageGeneratorMode::Independent)
		.OutputCount(UE_ARRAY_COUNT(ObjectDesignViews))
		.MaxOutputs(UE_ARRAY_COUNT(ObjectDesignViews))
		.Descriptions(DesignImages::OutputDescriptions)
		.FixedOutputs(true)
		.OnGeneratedImages(FOnGeneratedImages::CreateLambda([WeakPanel, OriginalPaths, InDetails, InPreviews](const TArray<FString>& InFiles)
		{
			const TSharedPtr<SObjectGenerationPanel> Panel = WeakPanel.Pin();
			UObjectAsset* Asset = Panel ? Panel->SourceAsset.Get() : nullptr;
			if (!Asset) return;
			if (!Panel->CanEditDesign() || DesignImages::GetPaths(Asset->GenerationSettings) != OriginalPaths)
			{
				Panel->Status = LOCTEXT("DesignChanged", "The images were saved. The design settings changed, so choose the saved files to use them.");
				return;
			}
			{
				const FScopedTransaction Transaction(LOCTEXT("SetDesignImages", "Set Object Design Images"));
				Asset->SetFlags(RF_Transactional);
				Asset->Modify();
				DesignImages::SetGeneratedPaths(Asset->GenerationSettings, InFiles);
			}
			if (const TSharedPtr<IDetailsView> Details = InDetails.Pin()) Details->ForceRefresh();
			if (const TSharedPtr<SWrapBox> Previews = InPreviews.Pin()) Panel->RefreshDesignPreviews(*Previews);
			Panel->Status = FText::Format(LOCTEXT("DesignImagesReady", "Assigned {0} design images."), FText::AsNumber(InFiles.Num()));
		})));
	FSlateApplication& Slate = FSlateApplication::Get();
	if (const TSharedPtr<SWindow> Parent = Slate.FindWidgetWindow(SharedThis(this)))
	{
		Slate.AddWindowAsNativeChild(Window, Parent.ToSharedRef());
	}
	else
	{
		Slate.AddWindow(Window);
	}
	return FReply::Handled();
}

FReply SObjectGenerationPanel::GenerateOrResume()
{
	const UObjectAsset* Source = SourceAsset.Get();
	if (bBusy || !PreviewFilename.IsEmpty() || !Source || !GEditor || GEditor->PlayWorld ||
		GEditor->bIsSimulatingInEditor || !CanGenerate || !CanGenerate())
	{
		return FReply::Handled();
	}
	if (TaskId.IsEmpty() && FObjectAssetEditorService::HasLocalEdits(*Source))
	{
		Finish(LOCTEXT("GenerationNeedsUneditedGeometry", "The source mesh has local edits. Generate into a object without mesh edits."));
		return FReply::Handled();
	}
	bBusy = true;
	PollUntil = FPlatformTime::Seconds() + ObjectTripoPollDuration;
	if (!TaskId.IsEmpty())
	{
		Poll();
		return FReply::Handled();
	}
	const FAIModelProfile* Profile = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Geometry);
	if (!Profile || Profile->Model.TrimStartAndEnd().IsEmpty())
	{
		Finish(LOCTEXT("MissingModel", "Choose a geometry model profile in Project Settings > AI Model."));
		return FReply::Handled();
	}
	if (!ObjectIsStudio(*Profile) && Profile->GetRequestAdapter() != TEXT("Tripo"))
	{
		Finish(FText::Format(LOCTEXT("UnsupportedAdapter", "The geometry adapter {0} is unavailable."),
			FText::FromName(Profile->GetRequestAdapter())));
		return FReply::Handled();
	}
	TaskProfile = *Profile;
	TaskSettings = Source->GenerationSettings;
	if (ObjectIsStudio(TaskProfile))
	{
		StartStudioGeneration();
		return FReply::Handled();
	}
	TaskProfile.Endpoint.TrimStartAndEndInline();
	while (TaskProfile.Endpoint.RemoveFromEnd(TEXT("/"))) {}
	if (!TaskProfile.Endpoint.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
	{
		Finish(LOCTEXT("MissingEndpoint", "Set an HTTPS endpoint for the selected geometry model profile."));
		return FReply::Handled();
	}
	const TSharedRef<FDesignSubmission> Submission = MakeShared<FDesignSubmission>();
	Submission->Boundary = TEXT("WHFramework-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Footer = TEXT("\r\n--") + Submission->Boundary + TEXT("--\r\n");
	const FTCHARToUTF8 FooterBytes(*Footer);
	for (const FObjectDesignView& View : ObjectDesignViews)
	{
		const FString Path = (Source->GenerationSettings.*View.Path).FilePath.TrimStartAndEnd();
		if (Path.IsEmpty()) continue;
		const FString Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), Path);
		const int64 Size = IFileManager::Get().FileSize(*Filename);
		TArray<uint8> ImageBytes;
		if (Size <= 0 || Size > ObjectTripoImageLimit || !FFileHelper::LoadFileToArray(ImageBytes, *Filename) ||
			ImageBytes.Num() > ObjectTripoImageLimit)
		{
			Finish(FText::Format(LOCTEXT("InvalidDesignPath", "Choose a readable {0} design image up to 20 MB."), View.Label));
			return FReply::Handled();
		}
		IImageWrapperModule& Images = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		const EImageFormat Format = Images.DetectImageFormat(ImageBytes.GetData(), ImageBytes.Num());
		if (Format != EImageFormat::PNG && Format != EImageFormat::JPEG)
		{
			Finish(FText::Format(LOCTEXT("InvalidDesignFormat", "Choose a PNG or JPEG file for the {0} view."), View.Label));
			return FReply::Handled();
		}
		const TSharedPtr<IImageWrapper> Image = Images.CreateImageWrapper(Format);
		if (!Image || !Image->SetCompressed(ImageBytes.GetData(), ImageBytes.Num()) || Image->GetWidth() <= 0 || Image->GetHeight() <= 0)
		{
			Finish(FText::Format(LOCTEXT("InvalidDesignImage", "The {0} design image could not be read."), View.Label));
			return FReply::Handled();
		}
		const TCHAR* Extension = Format == EImageFormat::PNG ? TEXT("png") : TEXT("jpeg");
		const FString Header = FString::Printf(TEXT("--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s.%s\"\r\n")
			TEXT("Content-Type: image/%s\r\n\r\n"), *Submission->Boundary, View.Key, Extension, Extension);
		const FTCHARToUTF8 HeaderBytes(*Header);
		const int32 BodySize = HeaderBytes.Length() + ImageBytes.Num() + FooterBytes.Length();
		if (BodySize > FMath::Max(1, TaskProfile.MaxInputBytes))
		{
			Finish(FText::Format(LOCTEXT("DesignExceedsProfileLimit", "The {0} design image exceeds the model profile's upload limit."), View.Label));
			return FReply::Handled();
		}
		FDesignUpload& Upload = Submission->Uploads.AddDefaulted_GetRef();
		Upload.View = View.Key;
		Upload.Body.Reserve(BodySize);
		Upload.Body.Append(reinterpret_cast<const uint8*>(HeaderBytes.Get()), HeaderBytes.Length());
		Upload.Body.Append(ImageBytes);
		Upload.Body.Append(reinterpret_cast<const uint8*>(FooterBytes.Get()), FooterBytes.Length());
	}
	if (Submission->Uploads.Num() > 1 && Submission->Uploads[0].View != ObjectDesignViews[0].Key)
	{
		Finish(LOCTEXT("MissingFront", "Add a front image to generate a model from multiple design views."));
		return FReply::Handled();
	}
	if (!Submission->Uploads.IsEmpty())
	{
		UploadDesignView(Submission);
		return FReply::Handled();
	}

	const FString Prompt = Description->GetText().ToString().TrimStartAndEnd();
	if (Prompt.IsEmpty() || Prompt.Len() > 1024)
	{
		Finish(LOCTEXT("PromptLength", "Enter a description between 1 and 1024 objects, or choose a design image."));
		return FReply::Handled();
	}
	const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("prompt"), Prompt);
	SubmitModel(TEXT("/generation/text-to-model"), Body);
	return FReply::Handled();
}

FReply SObjectGenerationPanel::Cancel()
{
	if (StudioProcess.IsValid())
	{
		if (FFileHelper::SaveStringToFile(TEXT("cancel"), *(StudioDirectory / TEXT("cancel"))))
		{
			Status = LOCTEXT("StudioCancelling", "Cancelling the Studio request…");
		}
		else
		{
			Status = LOCTEXT("StudioCancelFailed", "Could not send the cancellation request to the Studio client.");
		}
		return FReply::Handled();
	}
	StopProcessing();
	TaskId.Reset();
	Finish(LOCTEXT("GenerationCancelled", "Cancelled in Unreal. Any task already submitted to Tripo may still finish on the server."));
	return FReply::Handled();
}

FReply SObjectGenerationPanel::Apply()
{
	if (PreviewFilename.IsEmpty()) return FReply::Handled();
	FString Error;
	if (!ApplyModel || !ApplyModel(Error))
	{
		Finish(FText::Format(LOCTEXT("ApplyFailed", "Could not apply the object preview. {0}"), FText::FromString(Error)));
		return FReply::Handled();
	}
	// The applied source records this file as its import origin.
	PreviewFilename.Reset();
	Finish(LOCTEXT("Applied", "Changes applied. Save the object asset to keep them."));
	return FReply::Handled();
}

FReply SObjectGenerationPanel::Discard()
{
	if (PreviewFilename.IsEmpty()) return FReply::Handled();
	if (DiscardModel) DiscardModel();
	IFileManager::Get().Delete(*PreviewFilename, false, true);
	PreviewFilename.Reset();
	Finish(LOCTEXT("Discarded", "Preview discarded."));
	return FReply::Handled();
}

void SObjectGenerationPanel::UploadDesignView(TSharedRef<FDesignSubmission> InSubmission)
{
	const int32 Index = InSubmission->Tokens.Num();
	Status = FText::Format(LOCTEXT("UploadingDesign", "Uploading design image {0} of {1}…"), Index + 1, InSubmission->Uploads.Num());
	SendRequest(TEXT("/files"), TEXT("multipart/form-data; boundary=") + InSubmission->Boundary,
		MoveTemp(InSubmission->Uploads[Index].Body), [this, InSubmission](const FJsonObject& Data)
	{
		FString Token;
		if (!Data.TryGetStringField(TEXT("file_token"), Token) || Token.TrimStartAndEnd().IsEmpty())
		{
			Finish(LOCTEXT("MissingUploadToken", "Tripo did not return a file token for the uploaded design image."));
			return;
		}
		InSubmission->Tokens.Add(MoveTemp(Token));
		if (InSubmission->Tokens.Num() < InSubmission->Uploads.Num())
		{
			UploadDesignView(InSubmission);
			return;
		}
		const TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
		if (InSubmission->Tokens.Num() == 1)
		{
			Body->SetStringField(TEXT("input"), InSubmission->Tokens[0]);
			SubmitModel(TEXT("/generation/image-to-model"), Body);
			return;
		}
		TArray<TSharedPtr<FJsonValue>> Inputs;
		for (int32 ViewIndex = 0; ViewIndex < InSubmission->Uploads.Num(); ++ViewIndex)
		{
			const TSharedRef<FJsonObject> Input = MakeShared<FJsonObject>();
			Input->SetStringField(InSubmission->Uploads[ViewIndex].View, InSubmission->Tokens[ViewIndex]);
			Inputs.Add(MakeShared<FJsonValueObject>(Input));
		}
		Body->SetArrayField(TEXT("inputs"), MoveTemp(Inputs));
		SubmitModel(TEXT("/generation/multiview-to-model"), Body);
	});
}

void SObjectGenerationPanel::SubmitModel(const FString& InRoute, const TSharedRef<FJsonObject>& InBody)
{
	InBody->SetStringField(TEXT("model"), TaskProfile.Model.TrimStartAndEnd());
	const bool bTextured = TaskSettings.Material != EObjectGenerationMaterial::MeshOnly;
	InBody->SetBoolField(TEXT("texture"), bTextured);
	InBody->SetBoolField(TEXT("pbr"), TaskSettings.Material == EObjectGenerationMaterial::PBR);
	InBody->SetBoolField(TEXT("export_uv"), false);
	if (const TCHAR* Orientation = ObjectGetExportOrientation(TaskSettings.Orientation))
	{
		InBody->SetStringField(TEXT("export_orientation"), Orientation);
	}
	if (TaskSettings.Size == EObjectGenerationSize::Automatic)
	{
		InBody->SetBoolField(TEXT("auto_size"), true);
	}
	if (TaskSettings.bUseFaceLimit)
	{
		InBody->SetNumberField(TEXT("face_limit"), FMath::Max(1, TaskSettings.FaceLimit));
	}
	if (bTextured && TaskSettings.TextureQuality == EObjectGenerationTextureQuality::Detailed && ObjectSupportsDetailedTexture(&TaskProfile))
	{
		InBody->SetStringField(TEXT("texture_quality"), TEXT("detailed"));
	}
	Status = LOCTEXT("Submitting", "Submitting the Tripo generation task...");
	SendApi(InRoute, InBody, [this](const FJsonObject& Data)
	{
		FString Id;
		FGuid ParsedId;
		if (!Data.TryGetStringField(TEXT("task_id"), Id) || !FGuid::ParseExact(Id, EGuidFormats::DigitsWithHyphens, ParsedId))
		{
			Finish(LOCTEXT("MissingTask", "Tripo did not return a valid task ID. Check the task status on the Tripo platform."));
			return;
		}
		TaskId = MoveTemp(Id);
		PollUntil = FPlatformTime::Seconds() + ObjectTripoPollDuration;
		Poll();
	});
}

void SObjectGenerationPanel::SendApi(const FString& Route, const TSharedPtr<FJsonObject>& Body, FApiResult OnResult)
{
	TArray<uint8> Bytes;
	if (Body)
	{
		FString Json;
		FJsonSerializer::Serialize(Body.ToSharedRef(), TJsonWriterFactory<>::Create(&Json));
		const FTCHARToUTF8 Utf8(*Json);
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}
	SendRequest(Route, Body ? TEXT("application/json") : TEXT(""), MoveTemp(Bytes), MoveTemp(OnResult));
}

void SObjectGenerationPanel::SendRequest(const FString& Route, const FString& ContentType, TArray<uint8> Bytes, FApiResult OnResult)
{
	if (Bytes.Num() > FMath::Max(1, TaskProfile.MaxInputBytes))
	{
		Finish(LOCTEXT("RequestTooLarge", "The request exceeds the model profile's input limit."));
		return;
	}
	const FString KeyVariable = TaskProfile.KeyEnvironmentVariable.TrimStartAndEnd();
	const FString Key = UE::WHFramework::AI::ResolveModelCredential(KeyVariable);
	if (Key.IsEmpty())
	{
		Finish(FText::Format(LOCTEXT("MissingKey", "Set the API key for {0} in Project Settings > AI Model, or set its environment variable."),
			FText::FromString(KeyVariable)));
		return;
	}
	Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(TaskProfile.Endpoint + Route);
	Request->SetVerb(ContentType.IsEmpty() ? TEXT("GET") : TEXT("POST"));
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnGameThread);
	Request->SetHeader(TEXT("Authorization"), TEXT("Bearer ") + Key);
	Request->SetTimeout(FMath::Clamp(TaskProfile.TimeoutSeconds, 1.0f, 3600.0f));
	if (!ContentType.IsEmpty())
	{
		Request->SetHeader(TEXT("Content-Type"), ContentType);
		Request->SetContent(MoveTemp(Bytes));
	}
	const TWeakPtr<SObjectGenerationPanel> WeakThis = SharedThis(this);
	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis, OnResult = MoveTemp(OnResult), Route](FHttpRequestPtr CompletedRequest, FHttpResponsePtr Response, bool bConnected)
		{
			const TSharedPtr<SObjectGenerationPanel> Panel = WeakThis.Pin();
			if (!Panel || Panel->Request != CompletedRequest)
			{
				return;
			}
			Panel->Request.Reset();
			if (!bConnected || !Response)
			{
				Panel->Finish(Route == TEXT("/files") ?
					LOCTEXT("UploadConnection", "The connection dropped while uploading a design image. Start generation again to retry the upload.") :
					Route.StartsWith(TEXT("/generation/"))
					? LOCTEXT("UnknownSubmission", "The submission result is unknown. Check the task on the Tripo platform before submitting again.")
					: LOCTEXT("QueryConnection", "The connection dropped while checking the Tripo task. You can resume checking the same task."));
				return;
			}
			if (Response->GetContent().Num() > FMath::Max(1, Panel->TaskProfile.MaxResponseBytes))
			{
				Panel->Finish(LOCTEXT("ResponseTooLarge", "The generation service response exceeds the model profile's response limit."));
				return;
			}
			TSharedPtr<FJsonObject> Payload;
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), Payload);
			int32 Code = 0;
			if (Payload)
			{
				Payload->TryGetNumberField(TEXT("code"), Code);
			}
			if (Code == 2010)
			{
				Panel->Finish(LOCTEXT("InsufficientTripoBalance", "The Tripo API balance is too low to create this task (2010)."));
				return;
			}
			const TSharedPtr<FJsonObject>* Data = nullptr;
			if (!EHttpResponseCodes::IsOk(Response->GetResponseCode()) || Code != 0 || !Payload ||
				!Payload->TryGetObjectField(TEXT("data"), Data) || !Data->IsValid())
			{
				Panel->Finish(FText::Format(LOCTEXT("ApiError", "Tripo request failed (HTTP {0}, API {1})."),
					FText::AsNumber(Response->GetResponseCode()), FText::FromString(FString::FromInt(Code))));
				return;
			}
			OnResult(**Data);
		});
	const FHttpRequestPtr StartedRequest = Request;
	if (!StartedRequest->ProcessRequest() && Request == StartedRequest)
	{
		StartedRequest->OnProcessRequestComplete().Unbind();
		Request.Reset();
		Finish(LOCTEXT("ApiNotStarted", "Could not start the Tripo request."));
	}
}

void SObjectGenerationPanel::Poll()
{
	if (!bBusy || TaskId.IsEmpty()) return;
	if (FPlatformTime::Seconds() >= PollUntil)
	{
		Finish(LOCTEXT("PollTimeout", "Task polling paused. You can resume checking the same Tripo task."));
		return;
	}
	SendApi(TEXT("/tasks/") + TaskId, nullptr, [this](const FJsonObject& Data) { ReceiveTask(Data); });
}

void SObjectGenerationPanel::ReceiveTask(const FJsonObject& Data)
{
	FString TaskStatus;
	Data.TryGetStringField(TEXT("status"), TaskStatus);
	if (TaskStatus == TEXT("success"))
	{
		const TSharedPtr<FJsonObject>* Output = nullptr;
		FString ModelUrl;
		if (!Data.TryGetObjectField(TEXT("output"), Output) || !Output->IsValid() ||
			!(*Output)->TryGetStringField(TEXT("model_url"), ModelUrl) ||
			!ModelUrl.StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
		{
			TaskId.Reset();
			Finish(LOCTEXT("MissingModelUrl", "The model download link is missing or expired."));
			return;
		}
		Download(ModelUrl);
		return;
	}
	if (TaskStatus == TEXT("failed") || TaskStatus == TEXT("cancelled") ||
		TaskStatus == TEXT("banned") || TaskStatus == TEXT("expired"))
	{
		int32 ErrorCode = 0;
		Data.TryGetNumberField(TEXT("error_code"), ErrorCode);
		TaskId.Reset();
		Finish(FText::Format(LOCTEXT("TaskFailed", "Tripo generation ended ({0}, error code {1})."),
			FText::FromString(TaskStatus), FText::AsNumber(ErrorCode)));
		return;
	}
	int32 Progress = 0;
	Data.TryGetNumberField(TEXT("progress"), Progress);
	Status = FText::Format(LOCTEXT("TaskProgress", "Tripo task progress {0}%"), FText::AsNumber(FMath::Clamp(Progress, 0, 100)));
	const TWeakPtr<SObjectGenerationPanel> WeakThis = SharedThis(this);
	PollHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakThis](float)
	{
		if (const TSharedPtr<SObjectGenerationPanel> Panel = WeakThis.Pin())
		{
			Panel->PollHandle.Reset();
			Panel->Poll();
		}
		return false;
	}), ObjectTripoPollInterval);
}

void SObjectGenerationPanel::Download(const FString& ModelUrl)
{
	Status = LOCTEXT("Downloading", "Downloading the GLB...");
	Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(ModelUrl);
	Request->SetVerb(TEXT("GET"));
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnGameThread);
	Request->SetTimeout(180.f);
	const TWeakPtr<SObjectGenerationPanel> WeakThis = SharedThis(this);
	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis](FHttpRequestPtr CompletedRequest, FHttpResponsePtr Response, bool bConnected)
		{
			const TSharedPtr<SObjectGenerationPanel> Panel = WeakThis.Pin();
			if (!Panel || Panel->Request != CompletedRequest)
			{
				return;
			}
			Panel->Request.Reset();
			if (!bConnected || !Response || !EHttpResponseCodes::IsOk(Response->GetResponseCode()))
			{
				Panel->Finish(LOCTEXT("DownloadFailed", "GLB download failed. You can resume checking the same Tripo task."));
				return;
			}
			if (!ObjectIsTripoGlb(Response->GetContent()))
			{
				Panel->Finish(LOCTEXT("InvalidGlb", "The downloaded file is not a valid GLB 2.0 file."));
				return;
			}
			const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("ObjectGeneration/Tripo"));
			const FString Filename = Directory / (Panel->TaskId + TEXT(".glb"));
			if (!FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*Directory) ||
				!FFileHelper::SaveArrayToFile(Response->GetContent(), *Filename))
			{
				Panel->Finish(LOCTEXT("SaveFailed", "Could not save the downloaded GLB."));
				return;
			}
			Panel->PreviewDownloadedModel(Filename);
		});
	const FHttpRequestPtr StartedRequest = Request;
	if (!StartedRequest->ProcessRequest() && Request == StartedRequest)
	{
		StartedRequest->OnProcessRequestComplete().Unbind();
		Request.Reset();
		Finish(LOCTEXT("DownloadNotStarted", "Could not start the GLB download."));
	}
}

void SObjectGenerationPanel::PreviewDownloadedModel(const FString& Filename)
{
	FString Error;
	if (!PreviewModel || !PreviewModel(Filename, TaskSettings, Error))
	{
		IFileManager::Get().Delete(*Filename, false, true);
		Finish(FText::Format(LOCTEXT("PreviewFailed", "Could not prepare the object preview. {0}"), FText::FromString(Error)));
		return;
	}
	TaskId.Reset();
	PreviewFilename = Filename;
	Finish(LOCTEXT("PreviewReady", "Review the generated model in the viewport. Apply Changes to keep it, or Discard to remove the preview."));
}

void SObjectGenerationPanel::StartStudioGeneration()
{
#if PLATFORM_WINDOWS
	if (TaskSettings.Size == EObjectGenerationSize::Automatic)
	{
		Finish(LOCTEXT("StudioSize", "Studio supports Model Default or Target Height. Choose one under Size."));
		return;
	}
	const TSharedRef<FJsonObject> Job = MakeShared<FJsonObject>();
	const TSharedRef<FJsonObject> Views = MakeShared<FJsonObject>();
	for (const FObjectDesignView& View : ObjectDesignViews)
	{
		const FString Path = (TaskSettings.*View.Path).FilePath.TrimStartAndEnd();
		if (!Path.IsEmpty())
		{
			const FString Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), Path);
			const int64 Size = IFileManager::Get().FileSize(*Filename);
			if (Size <= 0 || Size > FMath::Min(20 * 1024 * 1024, TaskProfile.MaxInputBytes))
			{
				Finish(FText::Format(LOCTEXT("StudioImagePath", "Choose a readable {0} image within the Studio upload limit."), View.Label));
				return;
			}
			Views->SetStringField(View.Key, Filename);
		}
	}
	if (Views->Values.Num() > 1 && !Views->HasField(ObjectDesignViews[0].Key))
	{
		Finish(LOCTEXT("MissingFront", "Add a front image to generate a model from multiple design views."));
		return;
	}
	const FString Prompt = Description->GetText().ToString();
	if (Views->Values.IsEmpty() && Prompt.TrimStartAndEnd().IsEmpty())
	{
		Finish(LOCTEXT("StudioPromptRequired", "Enter a description or choose a design image."));
		return;
	}
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("WHFramework"));
	const FString Script = Plugin ? Plugin->GetBaseDir() / TEXT("Resources/Common/TripoStudio.py") : FString();
	const FString Python = FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Binaries/ThirdParty/Python3/Win64/python.exe"));
	if (!IFileManager::Get().FileExists(*Script) || !IFileManager::Get().FileExists(*Python))
	{
		Finish(LOCTEXT("StudioClientMissing", "The Studio client or Unreal's Python executable could not be found."));
		return;
	}
	const FString JobId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
	const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("ObjectGeneration/TripoStudio"));
	StudioDirectory = Root / JobId;
	Job->SetStringField(TEXT("endpoint"), TaskProfile.Endpoint.TrimStartAndEnd());
	if (const UObjectAsset* Source = SourceAsset.Get(); Source && Source->Id.IsValid())
	{
		Job->SetStringField(TEXT("asset_id"), Source->Id.ToString(EGuidFormats::DigitsWithHyphens));
	}
	Job->SetStringField(TEXT("model"), TaskProfile.Model.TrimStartAndEnd());
	Job->SetNumberField(TEXT("timeout_seconds"), FMath::Clamp(TaskProfile.TimeoutSeconds, 1.f, 3600.f));
	Job->SetStringField(TEXT("prompt"), Prompt);
	Job->SetObjectField(TEXT("views"), Views);
	const bool bTexture = TaskSettings.Material != EObjectGenerationMaterial::MeshOnly;
	Job->SetBoolField(TEXT("texture"), bTexture);
	if (bTexture)
	{
		Job->SetBoolField(TEXT("pbr"), TaskSettings.Material == EObjectGenerationMaterial::PBR);
		if (TaskSettings.TextureQuality == EObjectGenerationTextureQuality::Detailed && ObjectSupportsDetailedTexture(&TaskProfile))
		{
			Job->SetStringField(TEXT("texture_quality"), TEXT("detailed"));
		}
	}
	if (TaskSettings.bUseFaceLimit)
	{
		Job->SetNumberField(TEXT("face_limit"), TaskSettings.FaceLimit);
	}
	if (const TCHAR* Orientation = ObjectGetExportOrientation(TaskSettings.Orientation))
	{
		Job->SetStringField(TEXT("orientation"), Orientation);
	}
	FString Json;
	FJsonSerializer::Serialize(Job, TJsonWriterFactory<>::Create(&Json));
	if (!FPlatformFileManager::Get().GetPlatformFile().CreateDirectoryTree(*StudioDirectory) ||
		!FFileHelper::SaveStringToFile(Json, *(StudioDirectory / TEXT("job.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		CloseStudioProcess();
		Finish(LOCTEXT("StudioJobSave", "Could not write the Studio job settings."));
		return;
	}
	const FString LocalUv = FPlatformMisc::GetEnvironmentVariable(TEXT("USERPROFILE")) / TEXT(".local/bin/uv.exe");
	const FString Uv = IFileManager::Get().FileExists(*LocalUv) ? LocalUv : TEXT("uv.exe");
	const FString Params = FString::Printf(TEXT("run --no-project --python \"%s\" --script \"%s\" \"%s\""),
		*Python, *FPaths::ConvertRelativePathToFull(Script), *StudioDirectory);
	StudioProcess = FPlatformProcess::CreateProc(*Uv, *Params, true, true, true, nullptr, 0, *Root, nullptr);
	if (!StudioProcess.IsValid())
	{
		CloseStudioProcess();
		Finish(LOCTEXT("StudioUvMissing", "Could not start the Studio client. Install uv and make it available on PATH."));
		return;
	}
	Status = LOCTEXT("StudioStarting", "Starting the Tripo Studio client…");
	PollHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateSP(this, &SObjectGenerationPanel::UpdateStudioGeneration), 0.75f);
#else
	Finish(LOCTEXT("StudioWindowsOnly", "The Tripo Studio client is available in the Windows editor."));
#endif
}

bool SObjectGenerationPanel::UpdateStudioGeneration(float DeltaTime)
{
	const bool bRunning = FPlatformProcess::IsProcRunning(StudioProcess);
	FString Json;
	TSharedPtr<FJsonObject> State;
	FString Message;
	FString Phase;
	if (FFileHelper::LoadFileToString(Json, *(StudioDirectory / TEXT("status.json"))) &&
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), State) && State.IsValid())
	{
		State->TryGetStringField(TEXT("phase"), Phase);
		State->TryGetStringField(TEXT("message"), Message);
		if (!Message.IsEmpty() && !IFileManager::Get().FileExists(*(StudioDirectory / TEXT("cancel"))))
		{
			Status = FText::FromString(Message);
		}
	}
	if (bRunning)
	{
		if (FPlatformTime::Seconds() >= PollUntil + 10.0 * 60.0)
		{
			PollHandle.Reset();
			CloseStudioProcess();
			Finish(LOCTEXT("StudioTimeout", "Unreal stopped waiting for the Studio client. Check Studio for any submitted task."));
			return false;
		}
		return true;
	}
	PollHandle.Reset();
	const FString Filename = StudioDirectory / TEXT("model.glb");
	CloseStudioProcess();
	if (Phase != TEXT("success"))
	{
		Finish(Message.IsEmpty() ? LOCTEXT("StudioStopped", "The Studio client stopped before returning a result. Check uv and its Python dependencies.") :
			FText::FromString(Message));
		return false;
	}
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Filename) || !ObjectIsTripoGlb(Bytes))
	{
		IFileManager::Get().Delete(*Filename, false, true);
		Finish(LOCTEXT("InvalidGlb", "The downloaded file is not a valid GLB 2.0 file."));
		return false;
	}
	PreviewDownloadedModel(Filename);
	return false;
}

void SObjectGenerationPanel::CloseStudioProcess()
{
	if (StudioProcess.IsValid())
	{
		if (FPlatformProcess::IsProcRunning(StudioProcess))
		{
			FPlatformProcess::TerminateProc(StudioProcess, true);
		}
		FPlatformProcess::CloseProc(StudioProcess);
		StudioProcess.Reset();
	}
	if (!StudioDirectory.IsEmpty())
	{
		IFileManager::Get().Delete(*(StudioDirectory / TEXT("job.json")), false, true);
		StudioDirectory.Reset();
	}
}

void SObjectGenerationPanel::Finish(FText InStatus)
{
	Status = MoveTemp(InStatus);
	bBusy = false;
}

void SObjectGenerationPanel::StopProcessing()
{
	if (PollHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(PollHandle);
		PollHandle.Reset();
	}
	if (FHttpRequestPtr Active = MoveTemp(Request))
	{
		Active->OnProcessRequestComplete().Unbind();
		Active->CancelRequest();
	}
	CloseStudioProcess();
}

#undef LOCTEXT_NAMESPACE
