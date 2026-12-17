#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Json/Json.h"
#include "Memory/SmartPtr.h"
#include "Tools/Import/Importer.h"
#include "Tools/Import/ImportPreset.h"

namespace Lumina
{
    class CAsset;
    class CClass;
    struct SImportRecord;
}

namespace Lumina::ImportPipeline
{
    struct FImportSetup
    {
        // Laid over whatever the rules chose.
        TStrongObjectPtr<CImportPreset> Preset;

        // A JSON merge patch applied last, which the asset records as set by hand.
        FJsonValue Overrides;
    };

    enum class EImportStatus : uint8
    {
        NotImported,
        UpToDate,
        SourceChanged,
        SettingsChanged,
        SourceMissing,
    };

    // Defaults, then each matching rule's preset in order, then Setup's preset and overrides, then the processors' first step.
    NODISCARD EDITOR_API CImporter* CreateImporter(CClass* ImporterClass, const FImportRequest& Request, const FImportSetup& Setup, FString& OutError);

    // Resets the importer to its defaults and lays the rules, the preset and the overrides over them.
    EDITOR_API bool ResolveSettings(CImporter* Importer, const FImportRequest& Request, const FImportSetup& Setup, FString& OutError);

    // An importer set up the way Asset was last imported, reading SourcePath, or the asset's own source when that is empty.
    NODISCARD EDITOR_API CImporter* CreateReimporter(CAsset* Asset, FStringView SourcePath, FImportRequest& OutRequest, FString& OutError);

    // The importer that rebuilds Asset, the one it was imported with while that can still reimport it.
    NODISCARD EDITOR_API CClass* FindReimportClass(CAsset* Asset);

    NODISCARD EDITOR_API FString FindSourcePath(CAsset* Asset);

    NODISCARD EDITOR_API bool IsSetting(const CClass* ImporterClass, FStringView Key);

    // Every setting as JSON, object references as GUIDs.
    NODISCARD EDITOR_API FJsonValue SaveSettings(CImporter* Importer);

    // Refuses a key that names no setting, so a misspelled one is never silently ignored.
    EDITOR_API bool ApplySettings(CImporter* Importer, const FJsonValue& Patch, FString& OutError);

    // The importer's settings minus its class defaults, as a merge patch.
    NODISCARD EDITOR_API FJsonValue SettingsFromDefaults(CImporter* Importer);

    NODISCARD EDITOR_API uint64 ComputeFingerprint(CImporter* Importer, const FString& Settings);

    NODISCARD EDITOR_API uint64 HashSourceFile(FStringView Path);

    NODISCARD EDITOR_API EImportStatus GetImportStatus(CAsset* Asset, FString& OutDetail);

    NODISCARD EDITOR_API bool IsOutOfDate(EImportStatus Status);

    // Every asset under Folder, or Folder itself when it names one asset, that carries an import record.
    NODISCARD EDITOR_API TVector<CAsset*> FindImportedAssets(FStringView Folder);

    NODISCARD EDITOR_API const char* ToString(EImportStatus Status);

    // The preset an importer's settings were resolved with, if it still exists.
    NODISCARD EDITOR_API CImportPreset* FindProvenancePreset(const CImporter* Importer);

    // The presets that can be laid over ImporterClass.
    NODISCARD EDITOR_API TVector<CImportPreset*> FindPresetsFor(const CClass* ImporterClass);

    // A new preset at PackagePath holding the importer's settings, saved to disk.
    NODISCARD EDITOR_API TStrongObjectPtr<CImportPreset> CreatePreset(CImporter* Importer, FStringView PackagePath, FString& OutError);

    // Stores the importer's class and its settings minus defaults in Preset, and writes it to disk.
    EDITOR_API bool SavePreset(CImportPreset* Preset, CImporter* Importer, FString& OutError);

    // True when the preset was saved for ImporterClass or a class it derives from.
    NODISCARD EDITOR_API bool PresetAppliesTo(const CImportPreset* Preset, const CClass* ImporterClass);
}
