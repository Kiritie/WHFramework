#pragma once

#include "Editor.h"
#include "ScopedTransaction.h"

class FScopedGeneratedAssetTransaction final
{
public:
	FScopedGeneratedAssetTransaction()
		: Transaction(NSLOCTEXT("AssetBuild", "GenerateNativeProducts", "Generate Build Products"),
			GEditor && !GEditor->IsTransactionActive())
	{
	}

	~FScopedGeneratedAssetTransaction()
	{
		// Engine asset controllers open undo transactions while generating products.
		// Drop these records before cleanup so the staging packages can be deleted.
		Transaction.Cancel();
	}

private:
	FScopedTransaction Transaction;
};
