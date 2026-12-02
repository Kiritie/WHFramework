#pragma once

#include "Ability/Inventory/InventoryItemTypes.h"
#include "Ability/Inventory/InventorySnapshotTypes.h"
#include "CoreMinimal.h"
#include "Blueprint/DragDropOperation.h"
#include "Blueprint/UserWidget.h"
#include "WidgetAbilityInventorySlotBase.generated.h"

class UCommonImageN;
class UCommonTextBlockN;
class UCommonProgress;
class USizeBox;
class UWidgetAbilityInventoryBase;

UCLASS()
class WHFRAMEWORK_API UInventoryDragOperation : public UDragDropOperation
{
    GENERATED_BODY()

public:
    UPROPERTY()
    FGuid WorldEpoch;

    UPROPERTY()
    FGuid SourceSessionId;

    UPROPERTY()
    uint64 SourceRevision = 0;

    UPROPERTY()
    FGuid InventoryId;

    UPROPERTY()
    FInventorySlotKey Slot;

    UPROPERTY()
    FInventoryStackSignature Signature;

    UPROPERTY()
    int32 Quantity = 0;

    UPROPERTY()
    bool bChooseQuantity = false;
};

UCLASS()
class WHFRAMEWORK_API UWidgetAbilityInventorySlotBase : public UUserWidget
{
    GENERATED_BODY()

public:
    UWidgetAbilityInventorySlotBase(const FObjectInitializer& ObjectInitializer);
    void BindSlot(UWidgetAbilityInventoryBase* InPanel, const FGuid& InInventoryId, const FInventorySlotKey& InSlot);
    virtual void RefreshSlot(const FInventorySlotState& InState, const FText& InName, UObject* InIcon, const FText& InTooltip);
    void SetPending(bool bInPending);
    bool IsPending() const { return bPending; }
    void SetSelected(bool bInSelected);
    void SetCooldown(float InRemaining, float InDuration);
    void SetPresentation(FGameplayTag InFrameStyle, FGameplayTag InLockedStyle, FVector2D InIconExtent);
    FGuid GetInventoryId() const;
    FInventorySlotKey GetSlotKey() const;
    UWidgetAbilityInventoryBase* GetInventoryPanel() const;

protected:
    virtual TSharedRef<SWidget> RebuildWidget() override;
    virtual void NativeConstruct() override;
    virtual void NativeDestruct() override;
    virtual FReply NativeOnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual FReply NativeOnMouseButtonDoubleClick(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
    virtual void NativeOnDragDetected(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent, UDragDropOperation*& OutOperation) override;
    virtual bool NativeOnDrop(const FGeometry& InGeometry, const FDragDropEvent& InDragDropEvent, UDragDropOperation* InOperation) override;
    virtual FReply NativeOnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent) override;

    UPROPERTY(EditDefaultsOnly, meta = (Categories = "UI.Style.Brush"))
    FGameplayTag FrameStyleTag;

    UPROPERTY(EditDefaultsOnly, meta = (Categories = "UI.Style.Brush"))
    FGameplayTag LockedStyleTag;

    UPROPERTY(EditDefaultsOnly, meta = (Categories = "UI.Style.Text"))
    FGameplayTag CountStyleTag;

    UPROPERTY(EditDefaultsOnly)
    bool bFillIcon = false;

private:
    UPROPERTY(meta = (BindWidget))
    TObjectPtr<USizeBox> IconSize;

    FVector2D IconExtent = FVector2D(48.f);

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonImageN> Frame;

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonImageN> Icon;

    UPROPERTY(meta = (BindWidgetOptional))
    TObjectPtr<UCommonTextBlockN> IconFallbackName;

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonTextBlockN> Count;

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonTextBlockN> Status;

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonProgress> Cooldown;

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonImageN> SelectionMarker;

    UPROPERTY(meta = (BindWidget))
    TObjectPtr<UCommonImageN> PendingMarker;

    TWeakObjectPtr<UWidgetAbilityInventoryBase> Panel;
    FGuid InventoryId;
    FInventorySlotKey Slot;
    bool bPending = false;
    bool bSelected = false;
    bool bChooseQuantity = false;
    FInventorySlotState DisplayState;
    FText DisplayName;
    FText DisplayTooltip;
    TWeakObjectPtr<UObject> DisplayIcon;
    bool bHasDisplay = false;
    double CooldownEnd = 0.0;
    float CooldownDuration = 0.f;
    FTimerHandle CooldownTimer;
    void AdvanceCooldown();
    void RestoreCooldownTimer();
    void RefreshFrame();
    void RefreshIconSize();
};
