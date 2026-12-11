#pragma once

#include "Common/Animation/AnimationAuthoringTypes.h"
#include "Misc/Paths.h"

namespace AssetAnimationReplace
{
	bool ApplyLoopManifest(const FString& Filename, const TArray<FAnimationAuthoringClip>& Existing,
		TArray<FAnimationAuthoringClip>& Imported, FString& Error);

	inline void PreserveEmbeddedSourceName(const FString& ModelSource, const FString& AnimationSource,
		const TArray<FAnimationAuthoringClip>& Existing, TArray<FAnimationAuthoringClip>& Imported)
	{
		if (ModelSource.IsEmpty() ||
			!FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(ModelSource), FPaths::ConvertRelativePathToFull(AnimationSource)))
		{
			return;
		}
		// Interchange uses the filename for a single take and adds _Anim when geometry is imported with it.
		const FString Stem = FPaths::GetBaseFilename(AnimationSource);
		const FName StandaloneName(*Stem);
		const FName EmbeddedName(*(Stem + TEXT("_Anim")));
		const FAnimationAuthoringClip* Embedded = Existing.FindByPredicate([EmbeddedName](const FAnimationAuthoringClip& Clip)
		{
			return Clip.Name == EmbeddedName;
		});
		if (Embedded && Imported.Num() == 1 && Imported[0].Name == StandaloneName)
		{
			Imported[0].Name = Embedded->Name;
			Imported[0].Id = Embedded->Id;
			Imported[0].bIncludeInBuild = Embedded->bIncludeInBuild;
			Imported[0].bLoop = Embedded->bLoop;
			Imported[0].bLocked = Embedded->bLocked;
		}
	}

	inline void AppendTracked(TArray<FAnimationAuthoringClip>& Existing, TArray<FAnimationAuthoringClip>&& Imported)
	{
		Existing.RemoveAll([&Imported](const FAnimationAuthoringClip& Old)
		{
			return Imported.ContainsByPredicate([&Old](const FAnimationAuthoringClip& New) { return Old.Name == New.Name; });
		});
		Existing.Append(MoveTemp(Imported));
	}

	template<typename FileType>
	void PruneUntrackedFiles(TArray<FileType>& Files, const TArray<FAnimationAuthoringClip>& Clips)
	{
		TSet<FGuid> RetainedIds;
		for (const FAnimationAuthoringClip& Clip : Clips)
		{
			RetainedIds.Add(Clip.Id);
		}
		for (FileType& File : Files)
		{
			File.Clips.RemoveAll([&RetainedIds](const FGuid& Id) { return !RetainedIds.Contains(Id); });
		}
		Files.RemoveAll([](const FileType& File) { return File.Clips.IsEmpty(); });
	}

	template<typename FileType>
	bool Prepare(const TArray<FAnimationAuthoringClip>& Existing, const TArray<FileType>& Files, int32 PreviousFileIndex,
		FileType& ImportedFile, TArray<FAnimationAuthoringClip>& Imported, bool bConfirmReplacement, TSet<FGuid>& Replaced, FString& Error)
	{
		TSet<FName> Names;
		for (const FAnimationAuthoringClip& Clip : Imported)
		{
			if (Names.Contains(Clip.Name))
			{
				Error = TEXT("The FBX contains more than one animation with the same name: ") + Clip.Name.ToString();
				return false;
			}
			Names.Add(Clip.Name);
		}

		if (Files.IsValidIndex(PreviousFileIndex))
		{
			for (const FGuid& Id : Files[PreviousFileIndex].Clips)
			{
				Replaced.Add(Id);
			}
		}
		for (const FAnimationAuthoringClip& Clip : Existing)
		{
			if (Names.Contains(Clip.Name))
			{
				Replaced.Add(Clip.Id);
			}
		}
		if (!Replaced.IsEmpty() && bConfirmReplacement)
		{
			Error = TEXT("Confirm replacement of edited animation source data.");
			return false;
		}

		ImportedFile.Clips.Reset(Imported.Num());
		for (FAnimationAuthoringClip& Clip : Imported)
		{
			const FAnimationAuthoringClip* Previous = Existing.FindByPredicate([&Clip](const FAnimationAuthoringClip& Entry)
			{
				return Entry.Id == Clip.Id;
			});
			if (!Previous)
			{
				Previous = Existing.FindByPredicate([&Clip](const FAnimationAuthoringClip& Entry) { return Entry.Name == Clip.Name; });
			}
			if (Previous)
			{
				Clip.Id = Previous->Id;
				Clip.bIncludeInBuild = Previous->bIncludeInBuild;
				Clip.bLoop = Previous->bLoop;
				Clip.bLocked = Previous->bLocked;
			}
			ImportedFile.Clips.Add(Clip.Id);
		}
		return true;
	}

	template<typename FileType>
	void Apply(TArray<FAnimationAuthoringClip>& Existing, TArray<FileType>& Files, FileType&& ImportedFile,
		TArray<FAnimationAuthoringClip>&& Imported, const TSet<FGuid>& Replaced)
	{
		Existing.RemoveAll([&Replaced](const FAnimationAuthoringClip& Clip) { return Replaced.Contains(Clip.Id); });
		Existing.Append(MoveTemp(Imported));
		for (FileType& File : Files)
		{
			File.Clips.RemoveAll([&Replaced](const FGuid& Id) { return Replaced.Contains(Id); });
		}
		Files.RemoveAll([](const FileType& File) { return File.Clips.IsEmpty(); });
		Files.Add(MoveTemp(ImportedFile));
	}
}
