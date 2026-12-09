#pragma once

#include "CoreMinimal.h"
#include "Misc/Attribute.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"

class FPreviewScene;
class IDetailsView;
class SWidget;
class UMeshComponent;
struct FCharacterSourceBone;
struct FVoxelAssetSocket;

TSharedRef<SWidget> MakeAssetBoneDragHandle(const UObject& Source, FGuid Bone, const FText& Name);
TSharedRef<SWidget> MakeAssetBoneDropTarget(TWeakObjectPtr<const UObject> Source, TSharedRef<SWidget> Content,
	TFunction<bool(FGuid)> CanBind, TFunction<bool(FGuid)> Bind);

class FAssetSocketModelPreview : public TSharedFromThis<FAssetSocketModelPreview>
{
public:
	using FReadBones = TFunction<TConstArrayView<FCharacterSourceBone>()>;

	explicit FAssetSocketModelPreview(FPreviewScene& InScene);
	~FAssetSocketModelPreview();

	void BindSockets(UObject& Source, const TArray<FVoxelAssetSocket>& Sockets);
	void RegisterDetails(IDetailsView& Details, const UScriptStruct* SocketDetailsType, TAttribute<FGuid> SelectedSocket,
		TAttribute<bool> CanEdit, FReadBones ReadBones = {});
	void Update(TFunctionRef<TOptional<FTransform>(FGuid)> ResolveSocket);
	bool WithModelsHidden(TFunctionRef<bool()> Capture) const;

private:
	void SyncModels();

	struct FModel
	{
		FSoftObjectPath SourcePath;
		TStrongObjectPtr<UObject> Source;
		FSoftObjectPath ProductPath;
		TWeakObjectPtr<UObject> Product;
		FGuid BuildId;
		UMeshComponent* Component = nullptr;
		FName SocketName;
		TArray<FName> SocketNames;
		TOptional<FTransform> SocketInModel;
		FText Status;
	};

	void RefreshModel(FModel& Model);
	void RefreshModelSocket(FModel& Model);
	void RemoveComponent(FModel& Model);

	FPreviewScene& Scene;
	TWeakObjectPtr<UObject> AuthoringAsset;
	const TArray<FVoxelAssetSocket>* SourceSockets = nullptr;
	TMap<FGuid, FModel> Models;
	double NextRefreshTime = 0.0;
};
