#include "Asset/Creator/SAssetCreator.h"

#include "Asset/Creator/AssetCreationField.h"
#include "Asset/ImageGenerator/SImageGenerator.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "AssetCreatorIcon"

FReply SAssetCreator::GenerateIcon()
{
	const FAssetCreationTemplate* Template = FAssetCreationPlan::FindTemplate(Request.Template);
	if (!Template)
	{
		Report = LOCTEXT("MissingTemplate", "The publication template is unavailable.");
		return FReply::Handled();
	}
	const FString& Relative = Request.RelativePath;
	const FString& Name = Request.Name;
	const FString Root = Request.Target.IsNull() ? FAssetCreationPlan::ResolveTargetRoot(*Template, Request.Source) : Request.Target.GetLongPackageName();
	const FName Mount = FPackageName::GetPackageMountPoint(Root, false);
	const FString IconRoot = TEXT("Textures/Icon");
	const FString IconName = TEXT("T_Icon_") + Name;
	const FString IconFolder = Mount.ToString() / IconRoot / Relative;
	if (Mount.IsNone() || Name.IsEmpty() || Name.Contains(TEXT("/")) || Name.Contains(TEXT("\\")) ||
		Relative.StartsWith(TEXT("/")) || Relative.Contains(TEXT("\\")) || Relative.Contains(TEXT("..")) ||
		!FPackageName::IsValidLongPackageName(IconFolder / IconName))
	{
		Report = LOCTEXT("InvalidPath", "Enter a valid publication name and relative path before generating an icon.");
		return FReply::Handled();
	}

	auto Describe = [this](FName InField)
	{
		if (Request.Target.IsNull() && !Request.Fields.Contains(InField))
		{
			return FString();
		}
		UObject* Draft = FieldDrafts.FindRef(InField).Get();
		AssetCreation::FCreationField Field;
		if (Draft && Field.Find(*Draft, InField))
		{
			if (const FTextProperty* Property = CastField<FTextProperty>(Field.Property))
			{
				return Property->GetPropertyValue(Field.Value).ToString();
			}
		}
		return FString();
	};
	FString Subject = Describe(TEXT("Name"));
	if (Subject.IsEmpty())
	{
		Subject = Name;
	}
	FString Prompt = FString::Printf(TEXT("Create one game inventory icon for %s. Show one centered subject, with a clean readable silhouette and consistent visual weight at small size. No text, frame, floor, cast shadow or extra objects."), *Subject);
	const FString Detail = Describe(TEXT("Detail"));
	if (!Detail.IsEmpty())
	{
		Prompt += TEXT("\nAsset description: ") + Detail;
	}
	Prompt += Request.Template == TEXT("Voxel")
		? TEXT("\nMatch a stylized voxel game. Use clearly defined block shapes and readable pixel-scale material detail.")
		: TEXT("\nUse a stylized game-asset rendering, with simplified forms, clear materials and soft directional lighting.");

	FImageGeneratorOptions Options;
	Options.Size = FIntPoint(256, 256);
	Options.bTransparent = true;
	Options.TextureUsage = EImageGeneratorTextureUsage::UI;
	const FString SourceFolder = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("Assets") / IconRoot / Relative);
	const TSharedRef<SWindow> Child = SImageGenerator::MakeWindow(SImageGenerator::FArguments()
		.Prompt(Prompt)
		.Directory(SourceFolder)
		.ContentPath(IconFolder)
		.Name(IconName)
		.Options(Options)
		.OnGeneratedTexture(FOnGeneratedTexture::CreateSP(this, &SAssetCreator::OnIconGenerated)));
	IconGeneratorWindow = Child;
	FSlateApplication& Slate = FSlateApplication::Get();
	const TSharedPtr<SWindow> Parent = Slate.FindWidgetWindow(SharedThis(this));
	if (Parent)
	{
		Slate.AddWindowAsNativeChild(Child, Parent.ToSharedRef());
	}
	else
	{
		Slate.AddWindow(Child);
	}
	return FReply::Handled();
}

void SAssetCreator::OnIconGenerated(const FSoftObjectPath& InTexture, const FText& InStatus)
{
	SetAssetField(TEXT("Icon"), InTexture.ResolveObject());
	Report = InStatus;
}

void SAssetCreator::CloseIconGenerator()
{
	if (const TSharedPtr<SWindow> Existing = IconGeneratorWindow.Pin())
	{
		SImageGenerator::CloseWindow(Existing.ToSharedRef());
		IconGeneratorWindow.Reset();
	}
}

#undef LOCTEXT_NAMESPACE
