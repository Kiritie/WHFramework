#include "Asset/Authoring/AssetAuthoringToolPanels.h"

#include "DesktopPlatformModule.h"
#include "Framework/Application/SlateApplication.h"
#include "IDesktopPlatform.h"
#include "DetailLayoutBuilder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetAuthoringToolPanels"

void AssetAuthoringTransfer::BeginImport(FMenuBuilder& Menu)
{
	Menu.BeginSection(TEXT("Import"), LOCTEXT("Import", "Import"));
}

void AssetAuthoringTransfer::BeginExport(FMenuBuilder& Menu)
{
	Menu.BeginSection(TEXT("Export"), LOCTEXT("Export", "Export"));
}

FString AssetAuthoringTransfer::ChooseImportFile(const FText& Title, const FString& Directory, const TCHAR* FileTypes)
{
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	if (!Desktop) return {};
	TArray<FString> Files;
	const void* Parent = FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr);
	return Desktop->OpenFileDialog(Parent, Title.ToString(), Directory, FString(), FileTypes, 0, Files) && !Files.IsEmpty()
		? MoveTemp(Files[0]) : FString();
}

void SAssetAuthoringGeometryPanel::Construct(const FArguments& InArgs)
{
	const auto Content = [](const TSharedPtr<SWidget>& Widget)
	{
		return Widget.IsValid() ? Widget.ToSharedRef() : SNullWidget::NullWidget;
	};
	const auto Column = [&Content](TAttribute<FText> Heading, const TSharedPtr<SWidget>& Widget)
	{
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4, 4, 4, 2)
			[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFontBold()).Text(Heading)]
			+ SVerticalBox::Slot().FillHeight(1.0f)[Content(Widget)];
	};
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[
			SNew(SSplitter)
			+ SSplitter::Slot().Value(0.38f)[Column(LOCTEXT("Source", "Source"), InArgs._Source)]
			+ SSplitter::Slot().Value(0.38f)[Column(LOCTEXT("LODPreview", "LOD Preview"), InArgs._Comparison)]
			+ SSplitter::Slot().Value(0.24f)[Column(LOCTEXT("BuildSettings", "Build Settings"), InArgs._Options)]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)[Content(InArgs._Actions)]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[SNew(STextBlock).AutoWrapText(true).Text(InArgs._Status)]
	];
}

void SAssetAuthoringGeometryPanel::Open(const TSharedRef<SWidget>& Content, const TSharedPtr<SWindow>& Parent)
{
	const TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(LOCTEXT("GeometryAndLOD", "Geometry & LOD"))
		.ClientSize(FVector2D(1300.0f, 760.0f))
		[Content];
	FSlateApplication& Slate = FSlateApplication::Get();
	if (Parent)
	{
		Slate.AddWindowAsNativeChild(Window, Parent.ToSharedRef());
	}
	else
	{
		Slate.AddWindow(Window);
	}
}

#undef LOCTEXT_NAMESPACE
