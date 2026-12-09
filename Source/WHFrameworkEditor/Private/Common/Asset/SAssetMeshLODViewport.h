#pragma once

#include "Engine/TextureCube.h"
#include "SEditorViewport.h"
#include "UObject/StrongObjectPtr.h"

class FAdvancedPreviewScene;
class USkeletalMesh;
class USkeletalMeshComponent;
class UStaticMesh;
class UStaticMeshComponent;
template <typename OptionType> class SComboBox;

/** A read-only preview of one actual render LOD. LODIndex is zero-based for both mesh types. */
class SAssetMeshLODViewport final : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(SAssetMeshLODViewport) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& Args);
	virtual ~SAssetMeshLODViewport() override;
	void SetMesh(UStaticMesh* Static, USkeletalMesh* Skeletal, int32 LODIndex, bool bFocus = true);
	void LinkCamera(const TSharedRef<SAssetMeshLODViewport>& Other);
	void LinkCameraClient(const TSharedRef<FEditorViewportClient>& Other);
	static void CopyCamera(const FEditorViewportClient& Source, FEditorViewportClient& Destination);

protected:
	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override;

private:
	TSharedPtr<FAdvancedPreviewScene> Scene;
	TStrongObjectPtr<UTextureCube> NeutralSky;
	UStaticMeshComponent* StaticComponent = nullptr;
	USkeletalMeshComponent* SkeletalComponent = nullptr;
};

class SAssetMeshLODComparison final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetMeshLODComparison) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& Args);
	bool SetMesh(UObject* Mesh, const FText& Origin, int32 PreferredLOD = 0, bool bFocus = true);
	int32 GetLevel() const { return Level; }
	TSharedRef<SAssetMeshLODViewport> GetViewport() const { return Viewport.ToSharedRef(); }
	static FText FormatSourceStats(const UObject* Mesh);

private:
	static FText LevelName(int32 Index);
	void SelectLevel(int32 Index, bool bFocus);

	TSharedPtr<SAssetMeshLODViewport> Viewport;
	TSharedPtr<SComboBox<TSharedPtr<int32>>> LODSelector;
	TArray<TSharedPtr<int32>> Levels;
	TStrongObjectPtr<UObject> ComparedMesh;
	FText OriginLabel;
	FText Stats;
	int32 Level = 0;
};
