#pragma once

#include "Assets/Factories/Factory.h"
#include "Tools/Import/ImportPreset.h"
#include "ImportPresetFactory.generated.h"

namespace Lumina
{
    REFLECT()
    class CImportPresetFactory : public CFactory
    {
        GENERATED_BODY()
    public:

        TStrongObjectPtr<CObject> CreateNew(const FName& Name, CPackage* Package) override;

        FString GetAssetName() const override { return "Import Preset"; }
        FStringView GetDefaultAssetCreationName() override { return "NewImportPreset"; }
        FString GetAssetDescription() const override { return "Saved importer settings that an import or an import rule starts from."; }
        CClass* GetAssetClass() const override { return CImportPreset::StaticClass(); }
        FString GetCategory() const override { return "Import"; }
    };
}
