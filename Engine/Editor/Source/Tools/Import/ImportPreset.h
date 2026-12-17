#pragma once

#include "Assets/Asset.h"
#include "Config/DeveloperSettings.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Core/Object/SubclassOf.h"
#include "Tools/Import/Importer.h"
#include "ImportPreset.generated.h"

namespace Lumina
{
    // Saved importer settings that an import, or a rule matching its paths, starts from.
    REFLECT()
    class EDITOR_API CImportPreset : public CAsset
    {
        GENERATED_BODY()
    public:

        PROPERTY(Editable, Category = "Preset")
        TSubclassOf<CImporter> Importer;

        // A JSON merge patch over the importer's defaults, edited through the preset editor.
        PROPERTY(Hidden)
        FString Settings;
    };

    REFLECT()
    struct EDITOR_API SImportRule
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        FString Name;

        PROPERTY(Editable)
        bool bEnabled = true;

        // Wildcards over the source file name, such as *_N.png, where empty matches every file.
        PROPERTY(Editable)
        FString SourcePattern;

        // Wildcards over the destination asset path, such as /Game/Content/Creatures/*, where empty matches everywhere.
        PROPERTY(Editable)
        FString DestinationPattern;

        PROPERTY(Editable)
        TSoftObjectPtr<CImportPreset> Preset;
    };

    // Applied in order, each matching rule laying its preset over what the earlier ones left.
    REFLECT(MinimalAPI, ConfigFile = "/Config/ImportSettings.json", DisplayName = "Import Rules", Category = "Project")
    class CImportSettings : public CDeveloperSettings
    {
        GENERATED_BODY()
    public:

        PROPERTY(Editable, TitleProperty = "Name")
        TVector<SImportRule> Rules;
    };
}
