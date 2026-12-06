#pragma once

#include "Formula.h"
#include "Assets/Factories/Factory.h"
#include "FormulaFactory.generated.h"

namespace Lumina
{
    // Puts Formula in the content browser's New Asset menu.
    REFLECT()
    class CFormulaFactory : public CFactory
    {
        GENERATED_BODY()

    public:

        TStrongObjectPtr<CObject> CreateNew(const FName& Name, CPackage* Package) override { return NewObject<CFormula>(Package, Name); }

        FString GetAssetName() const override { return "Formula"; }
        FStringView GetDefaultAssetCreationName() override { return "NewFormula"; }
        FString GetAssetDescription() const override { return "A number worked out by a node graph."; }
        CClass* GetAssetClass() const override { return CFormula::StaticClass(); }
        FString GetCategory() const override { return "Examples"; }
    };
}
