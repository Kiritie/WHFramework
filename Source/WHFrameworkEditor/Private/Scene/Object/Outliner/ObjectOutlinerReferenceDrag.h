#pragma once

#include "Scene/Object/Asset/ObjectAsset.h"
#include "CoreMinimal.h"
#include "DragAndDrop/DecoratedDragDropOp.h"

enum class EObjectLocalReferenceKind : uint8
{
	Material,
	ModelTexture
};

class FObjectOutlinerReferenceDrag final : public FDecoratedDragDropOp
{
public:
	DRAG_DROP_OPERATOR_TYPE(FObjectOutlinerReferenceDrag, FDecoratedDragDropOp)

	TWeakObjectPtr<const UObjectAsset> Source;
	EObjectLocalReferenceKind Kind = EObjectLocalReferenceKind::Material;
	FGuid Entry;

	static TSharedRef<FObjectOutlinerReferenceDrag> New(const UObjectAsset& Asset, EObjectLocalReferenceKind Kind,
		FGuid Entry, const FText& Label)
	{
		TSharedRef<FObjectOutlinerReferenceDrag> Operation = MakeShared<FObjectOutlinerReferenceDrag>();
		Operation->Source = &Asset;
		Operation->Kind = Kind;
		Operation->Entry = Entry;
		Operation->DefaultHoverText = Label;
		Operation->Construct();
		return Operation;
	}
};
