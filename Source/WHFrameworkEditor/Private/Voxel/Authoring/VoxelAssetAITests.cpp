#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "UObject/StrongObjectPtr.h"
#include "JsonObjectConverter.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Authoring/VoxelAssetAIContract.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "AI/Providers/OpenAI/OpenAIResponseRequest.h"
#include "AI/AIManager.h"
#include "AI/AIRequestSession.h"

namespace VoxelAssetAIFlowTest
{
	class FRequest final : public IAIRequest
	{
	public:
		explicit FRequest(FString InResponse) : Response(MoveTemp(InResponse)) {}

		virtual bool BuildRequestPayload(const FAIRequestSettings&, const FAIRequestInput& InInput, FString& OutPayload, FText& OutError) const override
		{
			if (InInput.ContextJson.IsEmpty() || InInput.ParametersSchemaJson.IsEmpty() || InInput.FunctionName.IsEmpty())
			{
				OutError = FText::FromString(TEXT("The voxel request context or schema is missing."));
				return false;
			}
			OutPayload = InInput.ContextJson;
			return true;
		}

		virtual bool Start(const FAIRequestSettings&, const FAIRequestInput&, TFunction<void(const FAIRequestResult&)> InOnComplete, FText&) override
		{
			FAIRequestResult Result;
			Result.Status = EAIRequestStatus::Ready;
			Result.ArgumentsJson = Response;
			Result.bUsageKnown = true;
			Result.OutputTokens = 10;
			InOnComplete(Result);
			return true;
		}

		virtual void Cancel() override {}
		virtual bool IsRunning() const override { return false; }

	private:
		FString Response;
	};

	struct FState
	{
		TStrongObjectPtr<UVoxelAsset> Source;
		TSharedPtr<FAIRequestSession, ESPMode::ThreadSafe> Session;
		FAIRequestResult Result;
		FGuid Revision;
		FName Provider;
		double Deadline = 0;
		bool bCompleted = false;
	};
}

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(FVoxelAssetAIFlowCompletion, FAutomationTestBase*, Test, TSharedPtr<VoxelAssetAIFlowTest::FState>, State);

bool FVoxelAssetAIFlowCompletion::Update()
{
	if (!State->bCompleted && FPlatformTime::Seconds() < State->Deadline) return false;
	FAIManager* Manager = FAIManager::GetPtr();
	if (Manager) Manager->UnregisterProvider(State->Provider);
	if (!Test->TestTrue(TEXT("The provider completion reaches the session"), State->bCompleted)) return true;
	Test->TestEqual(TEXT("Known token use settles the reservation"), State->Session->GetReservedOrSpentTokens(), int64(10));
	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FString Summary;
	FString Error;
	if (!Test->TestTrue(TEXT("The model result parses"), FVoxelAssetAIContract::Parse(State->Result.ArgumentsJson, Groups, Summary, Error))) return true;
	TArray<FVoxelAssetEdit> Edits;
	for (const TSharedPtr<FVoxelAssetAIGroup>& Group : Groups) Edits.Append(Group->Edits);
	FVoxelAssetAIContract::PreserveProtectedFields(State->Source->Data, Edits);
	FVoxelAssetData Candidate;
	if (!Test->TestTrue(TEXT("The proposal stages against the source"), FVoxelAssetEditing::Stage(State->Source->Data, Edits, Candidate, Error)) ||
		!Test->TestTrue(TEXT("The proposal remains in scope"), FVoxelAssetAIContract::CheckScope(State->Source->Data, Candidate, EVoxelAssetAIScope::Content, FGuid(), Error))) return true;
	Test->TestTrue(TEXT("The candidate is committed against its captured revision"), FVoxelAssetEditing::Commit(*State->Source.Get(), State->Revision, Candidate, FText::FromString(TEXT("Accept test proposal")), Error));
	Test->TestEqual(TEXT("The committed source contains the proposed cell"), State->Source->Data.Parts[0].Cells.Num(), 1);
	Test->TestFalse(TEXT("A second commit with the stale revision is rejected"), FVoxelAssetEditing::Commit(*State->Source.Get(), State->Revision, Candidate, FText::FromString(TEXT("Stale proposal")), Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAIRequestFlowTest, "WHFramework.VoxelAsset.AI.RequestFlow", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAIRequestFlowTest::RunTest(const FString& Parameters)
{
	FAIManager* Manager = FAIManager::GetPtr();
	if (!TestNotNull(TEXT("The AI manager is available"), Manager)) return false;
	const TSharedPtr<VoxelAssetAIFlowTest::FState> State = MakeShared<VoxelAssetAIFlowTest::FState>();
	State->Source.Reset(NewObject<UVoxelAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	State->Source->InitializeNewAsset();
	State->Revision = State->Source->Revision;
	UVoxelAssetAIOptions* Options = NewObject<UVoxelAssetAIOptions>(GetTransientPackage());
	FAIRequestInput Input;
	FString Error;
	if (!TestTrue(TEXT("The source context and schema can be built"), FVoxelAssetAIContract::BuildInput(*State->Source.Get(), *Options, TEXT("Add one cell"), Input, Error))) return false;
	const FString Response = FString::Printf(TEXT(R"JSON({"Summary":"one cell","Groups":[{"Summary":"fill","Edits":[{"Type":"FillBox","Target":"%s","Secondary":"%s","Minimum":{"X":0,"Y":0,"Z":0},"Maximum":{"X":0,"Y":0,"Z":0}}]}]})JSON"),
		*State->Source->Data.Parts[0].Id.ToString(EGuidFormats::DigitsWithHyphens), *State->Source->Data.Palette[0].Id.ToString(EGuidFormats::DigitsWithHyphens));
	State->Provider = FName(*(TEXT("VoxelFlowTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	if (!TestTrue(TEXT("The test provider is registered"), Manager->RegisterProvider(State->Provider, [Response]() -> TSharedRef<IAIRequest> { return MakeShared<VoxelAssetAIFlowTest::FRequest>(Response); }))) return false;
	State->Session = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();
	FAIRequestSettings Settings;
	Settings.MaxOutputTokens = 100;
	FText RequestError;
	State->Deadline = FPlatformTime::Seconds() + 10.0;
	if (!TestTrue(TEXT("The request session starts"), State->Session->Start(State->Provider, Settings, Input, 1, 100, [State](const FAIRequestResult& Result)
	{
		State->Result = Result;
		State->bCompleted = true;
	}, RequestError)))
	{
		Manager->UnregisterProvider(State->Provider);
		AddError(RequestError.ToString());
		return false;
	}
	ADD_LATENT_AUTOMATION_COMMAND(FVoxelAssetAIFlowCompletion(this, State));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAIResponseTest, "WHFramework.VoxelAsset.AI.ResponseContract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAIResponseTest::RunTest(const FString& Parameters)
{
	FAIRequestResult Result;
	const FString Complete = TEXT(R"JSON({"id":"resp_test","model":"configured-model","status":"completed","output":[{"type":"function_call","name":"propose_content_edits","arguments":"{\"Summary\":\"test\",\"Groups\":[]}"}],"usage":{"input_tokens":20,"output_tokens":30,"total_tokens":50}})JSON");
	TestTrue(TEXT("Complete expected function is parsed"), FOpenAIResponseRequest::ParseResponse(Complete, TEXT("propose_content_edits"), Result));
	TestTrue(TEXT("Actual usage is known"), Result.bUsageKnown);
	TestEqual(TEXT("Actual output usage retained"), Result.OutputTokens, static_cast<int64>(30));
	const FString Incomplete = Complete.Replace(TEXT("\"status\":\"completed\""), TEXT("\"status\":\"incomplete\""));
	TestFalse(TEXT("A syntactically valid but incomplete response is never accepted"), FOpenAIResponseRequest::ParseResponse(Incomplete, TEXT("propose_content_edits"), Result));
	TestTrue(TEXT("Incomplete response has no reusable arguments"), Result.ArgumentsJson.IsEmpty());
	TestFalse(TEXT("Wrong tool name cannot execute"), FOpenAIResponseRequest::ParseResponse(Complete, TEXT("different_tool"), Result));
	const FString InvalidTrailingItem = TEXT(R"JSON({"status":"completed","output":[{"type":"function_call","name":"propose_content_edits","arguments":"{}"},null]})JSON");
	TestFalse(TEXT("An invalid item after a function rejects the entire response"), FOpenAIResponseRequest::ParseResponse(InvalidTrailingItem, TEXT("propose_content_edits"), Result));
	TestTrue(TEXT("Rejected responses do not expose partial function arguments"), Result.ArgumentsJson.IsEmpty());
	TestTrue(TEXT("Rejected responses do not expose a partial function name"), Result.FunctionName.IsEmpty());
	const FString Refusal = TEXT(R"JSON({"status":"completed","output":[{"type":"message","content":[{"type":"refusal","refusal":"test"}]}],"usage":null})JSON");
	TestFalse(TEXT("Refusal remains a failure to create a candidate"), FOpenAIResponseRequest::ParseResponse(Refusal, TEXT("propose_content_edits"), Result));
	TestEqual(TEXT("Refusal status is explicit"), static_cast<uint8>(Result.Status), static_cast<uint8>(EAIRequestStatus::Refused));
	TestFalse(TEXT("Missing usage is not inherited from a prior response"), Result.bUsageKnown);
	TestEqual(TEXT("Unknown usage is not zero"), Result.OutputTokens, static_cast<int64>(-1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAISchemaTest, "WHFramework.VoxelAsset.AI.TypedCommands", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAISchemaTest::RunTest(const FString& Parameters)
{
	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FString Summary;
	FString Error;
	const FString Allowed = TEXT(R"JSON({"Summary":"one cell","Groups":[{"Summary":"geometry","Edits":[{"Type":"FillBox","Target":"11111111-1111-1111-1111-111111111111","Secondary":"22222222-2222-2222-2222-222222222222","Minimum":{"X":0,"Y":0,"Z":0},"Maximum":{"X":0,"Y":0,"Z":0}}]}]})JSON");
	TestTrue(TEXT("Typed construction command is accepted"), FVoxelAssetAIContract::Parse(Allowed, Groups, Summary, Error));
	TestEqual(TEXT("One review group"), Groups.Num(), 1);
	if (Groups.Num() == 1 && Groups[0]->Edits.Num() == 1)
	{
		TestEqual(TEXT("Enum is the actual command enum"), static_cast<uint8>(Groups[0]->Edits[0].Type), static_cast<uint8>(EVoxelAssetEdit::FillBox));
		const FString EditHistory = FVoxelAssetAIContract::SerializeEdits(Groups[0]->Edits);
		TestTrue(TEXT("Voxel operation is recorded in edit history"), EditHistory.Contains(TEXT("FillBox")));
		TestFalse(TEXT("Edit history excludes the legacy polygon field"), EditHistory.Contains(TEXT("polygonSurface"), ESearchCase::IgnoreCase));
	}
	TestFalse(TEXT("Unapproved enum is rejected locally"), FVoxelAssetAIContract::Parse(Allowed.Replace(TEXT("FillBox"), TEXT("SetPaths")), Groups, Summary, Error));
	TestFalse(TEXT("Unknown payload field is rejected"), FVoxelAssetAIContract::Parse(Allowed.Replace(TEXT("\"Type\":\"FillBox\""), TEXT("\"ExecuteCode\":\"bad\",\"Type\":\"FillBox\"")), Groups, Summary, Error));
	TestFalse(TEXT("Fractional grid coordinate cannot be silently truncated"), FVoxelAssetAIContract::Parse(Allowed.Replace(TEXT("\"X\":0"), TEXT("\"X\":0.5")), Groups, Summary, Error));
	const FString Line = Allowed.Replace(TEXT("\"Type\":\"FillBox\""), TEXT("\"Type\":\"DrawLine\",\"Count\":1"));
	TestTrue(TEXT("Line command includes the brush width required by the editor"), FVoxelAssetAIContract::Parse(Line, Groups, Summary, Error));
	TestFalse(TEXT("Line command cannot omit the brush width"), FVoxelAssetAIContract::Parse(Line.Replace(TEXT(",\"Count\":1"), TEXT("")), Groups, Summary, Error));
	const FString Move = Line.Replace(TEXT("DrawLine"), TEXT("MoveKeys"));
	TestTrue(TEXT("Move key range carries clip, bone, bounds and offset"), FVoxelAssetAIContract::Parse(Move, Groups, Summary, Error));
	TestTrue(TEXT("Copy key range uses the same bounded parameters"), FVoxelAssetAIContract::Parse(Move.Replace(TEXT("MoveKeys"), TEXT("CopyKeys")), Groups, Summary, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAIScopeTest, "WHFramework.VoxelAsset.AI.ScopeAndDependencies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAILimitsTest, "WHFramework.VoxelAsset.AI.RequestAndResponseLimits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAILimitsTest::RunTest(const FString& Parameters)
{
	const FString Edit = TEXT(R"JSON({"Type":"RemovePart","Target":"11111111-1111-1111-1111-111111111111"})JSON");
	auto MakeCandidate = [&Edit](int32 GroupCount, int32 EditCount)
	{
		TArray<FString> Edits;
		for (int32 Index = 0; Index < EditCount; ++Index) Edits.Add(Edit);
		const FString Group = TEXT("{\"Summary\":\"test\",\"Edits\":[") + FString::Join(Edits, TEXT(",")) + TEXT("]}");
		TArray<FString> Groups;
		for (int32 Index = 0; Index < GroupCount; ++Index) Groups.Add(Group);
		return TEXT("{\"Summary\":\"test\",\"Groups\":[") + FString::Join(Groups, TEXT(",")) + TEXT("]}");
	};
	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FString Summary;
	FString Error;
	TestFalse(TEXT("No groups is rejected"), FVoxelAssetAIContract::Parse(MakeCandidate(0, 1), Groups, Summary, Error));
	TestTrue(TEXT("32 nonempty groups are accepted"), FVoxelAssetAIContract::Parse(MakeCandidate(32, 1), Groups, Summary, Error));
	TestFalse(TEXT("33 groups are rejected"), FVoxelAssetAIContract::Parse(MakeCandidate(33, 1), Groups, Summary, Error));
	TestFalse(TEXT("An empty edit group is rejected"), FVoxelAssetAIContract::Parse(MakeCandidate(1, 0), Groups, Summary, Error));
	TestTrue(TEXT("256 operations across groups are accepted"), FVoxelAssetAIContract::Parse(MakeCandidate(2, 128), Groups, Summary, Error));
	TestFalse(TEXT("More than 256 operations across groups are rejected"), FVoxelAssetAIContract::Parse(MakeCandidate(2, 129), Groups, Summary, Error));
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(GetTransientPackage());
	Asset->InitializeNewAsset();
	UVoxelAssetAIOptions* Options = NewObject<UVoxelAssetAIOptions>(GetTransientPackage());
	FAIRequestInput Input;
	if (TestTrue(TEXT("Build request with explicit limits"), FVoxelAssetAIContract::BuildInput(*Asset, *Options, TEXT("Edit the source"), Input, Error)))
	{
		TestTrue(TEXT("Request communicates group and edit limits"), Input.Instructions.Contains(TEXT("1 to 32 groups")) && Input.Instructions.Contains(TEXT("at most 256 edits")));
		TestTrue(TEXT("Request communicates array, string and numeric limits"), Input.Instructions.Contains(TEXT("4096 items")) && Input.Instructions.Contains(TEXT("4096 UTF-16")) && Input.Instructions.Contains(TEXT("-2147483647")));
		TestTrue(TEXT("Schema descriptions also communicate group bounds"), Input.ParametersSchemaJson.Contains(TEXT("Between 1 and 32")));
	}
	return true;
}

bool FVoxelAssetAIScopeTest::RunTest(const FString& Parameters)
{
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("ScopeTest");
	FVoxelAssetPart Selected;
	Selected.Id = FGuid::NewGuid();
	Selected.Name = TEXT("Selected");
	FVoxelAssetPart Outside;
	Outside.Id = FGuid::NewGuid();
	Outside.Name = TEXT("Outside");
	FVoxelAssetPalette SharedPalette;
	SharedPalette.Id = FGuid::NewGuid();
	SharedPalette.Name = TEXT("Shared");
	FVoxelAssetCell Cell;
	Cell.Palette = SharedPalette.Id;
	Selected.Cells.Add(Cell);
	Outside.Cells.Add(Cell);
	Source.Parts = {Selected, Outside};
	Source.Palette.Add(SharedPalette);
	FString Error;
	FVoxelAssetData Candidate = Source;
	Candidate.Parts[1].Parent = Selected.Id;
	TestFalse(TEXT("Reparenting an existing outside part into scope does not grant permission"), FVoxelAssetAIContract::CheckScope(Source, Candidate, EVoxelAssetAIScope::Part, Selected.Id, Error));
	Candidate = Source;
	Candidate.Palette[0].Color = FLinearColor::Red;
	TestFalse(TEXT("Part scope cannot recolor another part through a shared palette"), FVoxelAssetAIContract::CheckScope(Source, Candidate, EVoxelAssetAIScope::Part, Selected.Id, Error));
	TestTrue(TEXT("Explicit palette scope covers its consumers"), FVoxelAssetAIContract::CheckScope(Source, Candidate, EVoxelAssetAIScope::Palette, SharedPalette.Id, Error));
	FVoxelAssetEdit OrphanFill;
	OrphanFill.Type = EVoxelAssetEdit::FillBox;
	OrphanFill.Target = FGuid::NewGuid();
	OrphanFill.Secondary = SharedPalette.Id;
	TestFalse(TEXT("Partial acceptance cannot keep a fill while omitting its required new part"), FVoxelAssetEditing::Stage(Source, {OrphanFill}, Candidate, Error));
	TestEqual(TEXT("Rejected staging retains original source part count"), Source.Parts.Num(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAISelectionTest, "WHFramework.VoxelAsset.AI.ExactSelection", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAISelectionTest::RunTest(const FString& Parameters)
{
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("SelectionTest");
	FVoxelAssetPalette White;
	White.Id = FGuid::NewGuid();
	White.Name = TEXT("White");
	FVoxelAssetPalette Red;
	Red.Id = FGuid::NewGuid();
	Red.Name = TEXT("Red");
	Red.Color = FLinearColor::Red;
	Source.Palette = {White, Red};
	FVoxelAssetPart Part;
	Part.Id = FGuid::NewGuid();
	Part.Name = TEXT("SelectedPart");
	FVoxelAssetCell Cell;
	Cell.Palette = White.Id;
	Part.Cells.Add(Cell);
	Cell.Position = FIntVector(1, 0, 0);
	Part.Cells.Add(Cell);
	Source.Parts.Add(Part);
	FVoxelAssetPart Other;
	Other.Id = FGuid::NewGuid();
	Other.Name = TEXT("OtherPart");
	Cell.Position = FIntVector::ZeroValue;
	Other.Cells.Add(Cell);
	Source.Parts.Add(Other);
	const TArray<FIntVector> Selection = {FIntVector::ZeroValue};
	FString Error;
	auto IsAllowed = [&Source, &Part, &Selection, &Error](const FVoxelAssetData& Candidate)
	{
		return FVoxelAssetAIContract::CheckScope(Source, Candidate, EVoxelAssetAIScope::Selection, Part.Id, Error, Selection);
	};
	FVoxelAssetData Candidate = Source;
	Candidate.Parts[0].Cells[0].Palette = Red.Id;
	TestTrue(TEXT("Selected cell may use an existing palette without editing that palette"), IsAllowed(Candidate));
	Candidate = Source;
	Candidate.Parts[0].Cells[1].Palette = Red.Id;
	TestFalse(TEXT("Same part does not authorize a cell outside the frozen selection"), IsAllowed(Candidate));
	Candidate = Source;
	Candidate.Parts[1].Cells[0].Palette = Red.Id;
	TestFalse(TEXT("Same coordinate in another part is outside the selection"), IsAllowed(Candidate));
	Candidate = Source;
	Candidate.Parts[0].Cells.RemoveAt(1);
	TestFalse(TEXT("Deleting an unselected cell is rejected"), IsAllowed(Candidate));
	Candidate = Source;
	Candidate.Parts[0].Cells.RemoveAt(0);
	TestTrue(TEXT("Deleting a selected cell is allowed"), IsAllowed(Candidate));
	Candidate = Source;
	Cell.Position = FIntVector(2, 0, 0);
	Candidate.Parts[0].Cells.Add(Cell);
	TestFalse(TEXT("Adding outside the original coordinate set is rejected"), IsAllowed(Candidate));
	TestTrue(TEXT("A selected empty coordinate may be filled"), FVoxelAssetAIContract::CheckScope(Source, Candidate, EVoxelAssetAIScope::Selection, Part.Id, Error, {FIntVector(2, 0, 0)}));
	Candidate = Source;
	Candidate.Parts[0].LocalTransform.SetTranslation(FVector(10.0, 0.0, 0.0));
	TestFalse(TEXT("Part transform cannot move unselected cells indirectly"), IsAllowed(Candidate));
	Candidate = Source;
	Candidate.Palette[0].Color = FLinearColor::Blue;
	TestFalse(TEXT("Shared palette edit cannot recolor unselected cells indirectly"), IsAllowed(Candidate));
	Candidate = Source;
	FAnimationAuthoringBone Bone;
	Bone.Id = FGuid::NewGuid();
	Bone.Name = TEXT("OutsideBone");
	Candidate.Bones.Add(Bone);
	TestFalse(TEXT("Selection scope cannot alter a bone dependency"), IsAllowed(Candidate));
	TestFalse(TEXT("Selection cannot silently fall back to whole part"), FVoxelAssetAIContract::CheckScope(Source, Source, EVoxelAssetAIScope::Selection, Part.Id, Error));
	TArray<FIntVector> Oversized;
	Oversized.SetNum(FVoxelAssetAIContract::MaxSelectionCells + 1);
	TestFalse(TEXT("Explicit selection capacity is enforced"), FVoxelAssetAIContract::CheckScope(Source, Source, EVoxelAssetAIScope::Selection, Part.Id, Error, Oversized));

	const FString CrossingBox = FString::Printf(TEXT(R"JSON({"Summary":"crosses scope","Groups":[{"Summary":"fill","Edits":[{"Type":"FillBox","Target":"%s","Secondary":"%s","Minimum":{"X":0,"Y":0,"Z":0},"Maximum":{"X":2,"Y":0,"Z":0}}]}]})JSON"), *Part.Id.ToString(EGuidFormats::DigitsWithHyphens), *White.Id.ToString(EGuidFormats::DigitsWithHyphens));
	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FString Summary;
	if (TestTrue(TEXT("Adversarial box remains a syntactically valid typed operation"), FVoxelAssetAIContract::Parse(CrossingBox, Groups, Summary, Error)) && Groups.Num() == 1)
	{
		if (TestTrue(TEXT("Box is geometrically valid"), FVoxelAssetEditing::Stage(Source, Groups[0]->Edits, Candidate, Error)))
		{
			TestFalse(TEXT("Actual changed coordinates reject the otherwise valid wide box"), IsAllowed(Candidate));
		}
	}

	UVoxelAsset* Asset = NewObject<UVoxelAsset>(GetTransientPackage());
	Asset->Data = Source;
	Asset->Revision = FGuid::NewGuid();
	UVoxelAssetAIOptions* Options = NewObject<UVoxelAssetAIOptions>(GetTransientPackage());
	Options->Scope = EVoxelAssetAIScope::Selection;
	Options->ScopeId = Part.Id;
	Options->Selection = Selection;
	FAIRequestInput Input;
	if (TestTrue(TEXT("Selection snapshot can be serialized"), FVoxelAssetAIContract::BuildInput(*Asset, *Options, TEXT("Recolor only these cells"), Input, Error)))
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("Context is valid JSON"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Input.ContextJson), Root));
		if (Root.IsValid())
		{
			FVoxelAssetData Sent;
			const TSharedPtr<FJsonObject>* Data = nullptr;
			if (TestTrue(TEXT("Context includes the scoped data"), Root->TryGetObjectField(TEXT("Data"), Data)) && Data)
			{
				TestTrue(TEXT("Scoped data decodes as source values"), FJsonObjectConverter::JsonObjectToUStruct((*Data).ToSharedRef(), FVoxelAssetData::StaticStruct(), &Sent, 0, 0));
				TestEqual(TEXT("Unrelated part metadata is omitted for a root-part selection"), Sent.Parts.Num(), 1);
				if (Sent.Parts.Num() == 1)
				{
					TestEqual(TEXT("Only selected source cells are sent"), Sent.Parts[0].Cells.Num(), 1);
				}
			}
			TestTrue(TEXT("Original selection coordinate list is included in the request preview"), Root->HasTypedField<EJson::Array>(TEXT("Selection")));
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetReferenceImageTest, "WHFramework.VoxelAsset.AI.ReferenceImages", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetReferenceImageTest::RunTest(const FString& Parameters)
{
	FAIRequestSettings Settings;
	Settings.Endpoint = TEXT("https://api.openai.com/v1/responses");
	Settings.Model = TEXT("vision-capable-configured-model");
	FAIRequestInput Input;
	Input.Prompt = TEXT("Use the selected reference");
	Input.FunctionName = TEXT("propose_content_edits");
	Input.ContextJson = TEXT("{}");
	Input.ParametersSchemaJson = TEXT("{\"type\":\"object\",\"properties\":{},\"required\":[],\"additionalProperties\":false}");
	FAIRequestImage Image;
	Image.DisplayName = TEXT("reference.png");
	Image.MimeType = TEXT("image/png");
	Image.Bytes = {137, 80, 78, 71, 13, 10, 26, 10};
	Input.Images.Add(Image);
	FString Payload;
	FText Error;
	TestTrue(TEXT("Image is encoded without service call"), FOpenAIResponseRequest::BuildPayload(Settings, Input, Payload, Error));
	TestTrue(TEXT("Responses image content exists"), Payload.Contains(TEXT("input_image")));
	TestTrue(TEXT("Embedded snapshot has expected encoding"), Payload.Contains(TEXT("data:image/png;base64,iVBORw0KGgo=")));
	Input.Images[0].MimeType = TEXT("text/html");
	TestFalse(TEXT("Unsupported image MIME is rejected"), FOpenAIResponseRequest::BuildPayload(Settings, Input, Payload, Error));
	Input.Images = {Image, Image, Image, Image, Image};
	TestFalse(TEXT("Image count is bounded"), FOpenAIResponseRequest::BuildPayload(Settings, Input, Payload, Error));
	Input.Images = {Image};
	Settings.MaxInputBytes = 16;
	TestFalse(TEXT("Final encoded body budget is enforced"), FOpenAIResponseRequest::BuildPayload(Settings, Input, Payload, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetLayerProtectionTest, "WHFramework.VoxelAsset.AI.LayerProtection", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetLayerProtectionTest::RunTest(const FString& Parameters)
{
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("LayerLockTest");
	FAnimationAuthoringBone Bone;
	Bone.Id = FGuid::NewGuid();
	Bone.Name = TEXT("Root");
	Source.Bones.Add(Bone);
	FAnimationAuthoringClip Clip;
	Clip.Id = FGuid::NewGuid();
	Clip.Name = TEXT("Idle");
	FAnimationAuthoringLayer Layer;
	Layer.Id = FGuid::NewGuid();
	Layer.Name = TEXT("Correction");
	Layer.bLocked = true;
	Clip.Layers.Add(Layer);
	Source.Clips.Add(Clip);
	TArray<FVoxelAssetEdit> Edits;
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetClip;
	Edit.Clip = Clip;
	Edit.Clip.Layers[0].bLocked = false;
	Edits.Add(Edit);
	FVoxelAssetAIContract::PreserveProtectedFields(Source, Edits);
	TestTrue(TEXT("AI cannot clear an existing layer lock"), Edits[0].Clip.Layers[0].bLocked);
	FString Error;
	FVoxelAssetData Candidate;
	if (!TestTrue(TEXT("Layer-lock fixture is valid"), FVoxelAssetEditing::Validate(Source, Error)))
	{
		return false;
	}
	Edits[0].Clip.Layers[0].Weight = 0.25f;
	TestFalse(TEXT("SetClip cannot change a locked layer"), FVoxelAssetEditing::Stage(Source, Edits, Candidate, Error));
	Edits[0].Clip.Layers.Reset();
	TestFalse(TEXT("SetClip cannot remove a locked layer"), FVoxelAssetEditing::Stage(Source, Edits, Candidate, Error));
	const FString Schema = FVoxelAssetAIContract::BuildSchema();
	TestTrue(TEXT("Typed schema includes curve tangents"), Schema.Contains(TEXT("ArriveTranslationTangent")));
	TestTrue(TEXT("Typed schema includes cubic interpolation"), Schema.Contains(TEXT("CubicHermite")));
	return true;
}


#endif
