#include "Task/TestingTaskObservation.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "Task/Base/TaskAsset.h"
#include "Task/Base/TaskAssetReferenceTask.h"
#include "Task/Base/TaskBase.h"
#include "Task/TaskModule.h"

TSharedRef<FJsonObject> FTestingTaskObservation::Capture(UWorld& World, const FGuid& PlayerId)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	UTaskModule* Module = UTaskModule::GetPtr(&World);
	if (!Module || !PlayerId.IsValid())
	{
		Result->SetBoolField(TEXT("success"), false);
		Result->SetStringField(TEXT("error"), TEXT("Player task state is unavailable."));
		return Result;
	}
	Result->SetBoolField(TEXT("success"), true);
	Result->SetStringField(TEXT("world"), World.GetPathName());
	Result->SetNumberField(TEXT("worldSeconds"), World.GetTimeSeconds());
	TArray<TSharedPtr<FJsonValue>> Tasks;
	TSet<const UTaskBase*> Visited;
	TMap<const UTaskBase*, TSharedPtr<FJsonObject>> VisibleTasks;
	const UTaskBase* Current = Module->GetCurrentTask(PlayerId);
	TFunction<void(const UTaskBase*)> Collect = [&](const UTaskBase* Task)
	{
		if (!IsValid(Task) || Task->TaskState == ETaskState::None || Task->IsLeaved() || Visited.Contains(Task)) return;
		Visited.Add(Task);
		if (!Task->IsA<UTaskAssetReferenceTask>())
		{
			const FTaskReference Reference = Task->GetTaskAsset()->MakeTaskReference(Task->TaskGUID);
			const TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("asset"), Reference.Asset.ToSoftObjectPath().ToString());
			Item->SetStringField(TEXT("instanceId"), Reference.InstanceID.ToString());
			Item->SetStringField(TEXT("id"), Reference.TaskGUID);
			Item->SetStringField(TEXT("name"), Task->TaskDisplayName.ToString());
			Item->SetStringField(TEXT("description"), Task->TaskDescription.ToString());
			Item->SetStringField(TEXT("stage"), StaticEnum<ETaskStage>()->GetNameStringByValue(static_cast<int64>(Task->GetTaskStage())));
			Item->SetBoolField(TEXT("tracked"), Task == Current);
			Item->SetBoolField(TEXT("requiresTurnIn"), Task->bRequireExplicitTurnIn);
			TArray<TSharedPtr<FJsonValue>> Objectives;
			for (const FTaskObjective& Objective : Task->Objectives)
			{
				const TSharedRef<FJsonObject> Value = MakeShared<FJsonObject>();
				Value->SetStringField(TEXT("id"), Objective.ObjectiveID.ToString());
				Value->SetStringField(TEXT("description"), Objective.Description.ToString());
				Value->SetNumberField(TEXT("progress"), Task->GetObjectiveProgress(Objective.ObjectiveID));
				Value->SetNumberField(TEXT("required"), Objective.RequiredCount);
				Value->SetBoolField(TEXT("optional"), Objective.bOptional);
				Objectives.Add(MakeShared<FJsonValueObject>(Value));
			}
			Item->SetArrayField(TEXT("objectives"), Objectives);
			VisibleTasks.Add(Task, Item);
			Tasks.Add(MakeShared<FJsonValueObject>(Item));
		}
		for (const UTaskBase* Child : Task->SubTasks) Collect(Child);
	};
	for (const UTaskAsset* Asset : Module->GetVisibleAssets(PlayerId))
	{
		if (Asset) for (const UTaskBase* Task : Asset->RootTasks) Collect(Task);
	}
	for (const TPair<const UTaskBase*, TSharedPtr<FJsonObject>>& Entry : VisibleTasks)
	{
		const UTaskBase* Parent = Entry.Key->ParentTask;
		while (Parent && !VisibleTasks.Contains(Parent)) Parent = Parent->ParentTask;
		Entry.Value->SetStringField(TEXT("parentId"), Parent ? Parent->TaskGUID : FString());
	}
	Result->SetArrayField(TEXT("tasks"), Tasks);
	return Result;
}
