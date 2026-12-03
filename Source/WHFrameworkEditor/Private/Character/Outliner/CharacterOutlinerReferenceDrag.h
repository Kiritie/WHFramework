#pragma once

#include "Character/Asset/CharacterAsset.h"
#include "CoreMinimal.h"
#include "DragAndDrop/DecoratedDragDropOp.h"

enum class ECharacterLocalReferenceKind : uint8
{
	Material,
	ModelTexture
};

class FCharacterOutlinerReferenceDrag final : public FDecoratedDragDropOp
{
public:
	DRAG_DROP_OPERATOR_TYPE(FCharacterOutlinerReferenceDrag, FDecoratedDragDropOp)

	TWeakObjectPtr<const UCharacterAsset> Source;
	ECharacterLocalReferenceKind Kind = ECharacterLocalReferenceKind::Material;
	FGuid Entry;

	static TSharedRef<FCharacterOutlinerReferenceDrag> New(const UCharacterAsset& Asset, ECharacterLocalReferenceKind Kind,
		FGuid Entry, const FText& Label)
	{
		TSharedRef<FCharacterOutlinerReferenceDrag> Operation = MakeShared<FCharacterOutlinerReferenceDrag>();
		Operation->Source = &Asset;
		Operation->Kind = Kind;
		Operation->Entry = Entry;
		Operation->DefaultHoverText = Label;
		Operation->Construct();
		return Operation;
	}
};
