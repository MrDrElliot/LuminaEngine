#pragma once

#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Json/Json.h"
#include "Core/Object/InstancedStruct.h"
#include "Assets/Asset.h"
#include "Tools/Import/ImportProcessor.h"
#include "Importer.generated.h"

namespace Lumina
{
    class CStruct;
    class FScopedSlowTask;
    struct SImportRecord;
    class CAsset;

    struct FImportRequest
    {
        FFixedString SourcePath;

        /** Destination package path, extension already stripped. */
        FFixedString DestinationPath;

        // An asset already at a path this import would create is replaced in place rather than copied under a new name.
        bool bReplaceExisting = false;
    };

    struct FImportResult
    {
        // Pinned, since destroying one entry can release the last reference to another and free it early.
        /** Everything the import minted, in creation order; the caller saves and tears down in reverse. */
        TVector<TStrongObjectPtr<CObject>> CreatedObjects;

        // Left with no file by a failed save, and only safe to discard once their exports are gone.
        TVector<CPackage*> UnsavedPackages;

        FString Error;

        NODISCARD bool Succeeded() const { return Error.IsEmpty(); }

        // Turns an import that made nothing into an error, then lets every created asset go and frees the names of unsaved ones.
        EDITOR_API void Finish(const FImportRequest& Request);
    };

    // Where an importer's settings came from, which each asset it can reimport records.
    struct FImportProvenance
    {
        // The settings the rules produced, before the preset.
        FJsonValue       Ruled;
        // The settings rules and the preset produced, before anything was set by hand.
        FJsonValue       Base;
        // The settings as the import was committed, before any processor ran.
        FJsonValue       Confirmed;
        FString          Preset;
        TVector<FString> Rules;
        uint64           SourceHash = 0;
    };

    /**
     * One source-format importer. The instance IS the import: its reflected properties are the settings the
     * editor edits through FPropertyTable, and its members hold whatever intermediate state the source parse
     * produced. The pipeline runs ParseSource (off-thread) -> settings -> BuildAssets (off-thread), then the
     * instance is discarded.
     */
    REFLECT()
    class EDITOR_API CImporter : public CObject
    {
        GENERATED_BODY()
    public:

        void PostCreateCDO() override;

        /** Each including the leading dot. */
        virtual void GetSupportedExtensions(TVector<FStringView>& OutExtensions) const { }

        virtual bool SupportsExtension(FStringView Ext) const;

        /** Higher wins when two importers claim the same extension. */
        virtual int32 GetPriority() const { return 0; }

        virtual FStringView GetImporterDisplayName() const { return "Asset"; }

        /** False imports immediately with defaults, no settings dialog. */
        virtual bool HasSettingsDialogue() const { return false; }

        /** Parse + discovery + dedup. Runs on a worker; must not touch the main thread. */
        virtual bool ParseSource(const FImportRequest& Request, FString& OutError, FScopedSlowTask* Progress) { return true; }

        /** Main-thread pass over the parse result, for work the worker deliberately skipped (thumbnails). */
        virtual void PrepareSettingsPreview() { }

        // Commits the settings, runs the processors' first step, then BuildAssets.
        void Build(const FImportRequest& Request, FImportResult& OutResult, FScopedSlowTask* Progress);

        /** Drawn under the reflected property table in the import dialogue. */
        virtual void DrawSourcePreview() { }

        /** Drops the parsed source data; called once the import is committed or canceled. */
        virtual void ReleaseSourceData() { }

        //~ Reimport replaces the data of an existing asset in place, so every reference to it survives.

        virtual bool CanReimport(const CStruct* AssetClass) const { return false; }
        virtual FString GetReimportSourcePath(const CObject* Asset) const { return FString(); }

        // ReimportAsset bracketed like Build, then the asset's record rewritten; the caller saves the asset.
        bool Reimport(CObject* Asset, const FImportRequest& Request, FScopedSlowTask* Progress);

        void RunPostParseMesh(const FImportRequest& Request, Import::Mesh::FMeshImportData& Data);

        // Runs the processors' last step on Asset and writes its import record, so call it just before the asset is saved.
        void PrepareImportedAsset(CObject* Asset, const FImportRequest& Request);

        NODISCARD SImportRecord MakeImportRecord(const FImportRequest& Request);

        // Run in order at each stage of the import, and kept with the other settings in presets, rules and records.
        PROPERTY(Editable, Category = "Processors")
        TVector<TInstancedStruct<SImportProcessor>> Processors;

        FImportProvenance Provenance;

    protected:

        /** Processing + asset creation + serialization. Runs on a worker. */
        virtual void BuildAssets(const FImportRequest& Request, FImportResult& OutResult, FScopedSlowTask* Progress) { }

        virtual bool ReimportAsset(CObject* Asset, const FImportRequest& Request, FScopedSlowTask* Progress) { return false; }

    private:

        void BeginBuild(const FImportRequest& Request);
    };

    REFLECT()
    class EDITOR_API CImporterRegistry : public CObject
    {
        GENERATED_BODY()
    public:

        static CImporterRegistry& Get();

        void RegisterImporter(CImporter* Importer);

        const TVector<CImporter*>& GetImporters() const { return Importers; }

        /** The highest-priority importer CDO claiming Ext, or null. */
        CImporter* FindImporterForExtension(FStringView Ext) const;

        CImporter* FindReimporter(const CStruct* AssetClass) const;

        static CImporter* CreateImporterOfClass(CClass* ImporterClass);
        static void DestroyImporter(CImporter* Importer);

    private:

        TVector<CImporter*> Importers;
    };
}
