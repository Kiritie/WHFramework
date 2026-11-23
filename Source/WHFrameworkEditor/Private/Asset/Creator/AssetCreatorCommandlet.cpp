#include "Asset/Creator/AssetCreatorCommandlet.h"

#include "Asset/Creator/AssetCreationPlan.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"

UAssetCreatorCommandlet::UAssetCreatorCommandlet()
{
	IsEditor = true;
	LogToConsole = true;
}

int32 UAssetCreatorCommandlet::Main(const FString& InParameters)
{
	FString File;
	FString Json;
	if (!FParse::Value(*InParameters, TEXT("Job="), File) || !FFileHelper::LoadFileToString(Json, *File))
	{
		UE_LOG(LogTemp, Error, TEXT("AssetCreator requires -Job=<JSON array file> and optional -Apply and -Report=<filename>."));
		return 1;
	}
	bool bSucceeded = false;
	FString JsonReport;
	const FString Report = FAssetCreationPlan::RunBatch(Json, FParse::Param(*InParameters, TEXT("Apply")), &bSucceeded, &JsonReport);
	UE_LOG(LogTemp, Display, TEXT("%s"), *Report);
	FString ReportPath;
	if (FParse::Value(*InParameters, TEXT("Report="), ReportPath) &&
		!FFileHelper::SaveStringToFile(ReportPath.EndsWith(TEXT(".json")) ? JsonReport : Report, *ReportPath))
	{
		UE_LOG(LogTemp, Error, TEXT("Could not save report to %s"), *ReportPath);
		return 1;
	}
	return bSucceeded ? 0 : 1;
}

