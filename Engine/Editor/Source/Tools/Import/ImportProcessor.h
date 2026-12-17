#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "ImportProcessor.generated.h"

namespace Lumina
{
    class CImporter;
    class CObject;
    struct FImportRequest;

    namespace Import::Mesh
    {
        struct FMeshImportData;
    }

    struct FImportContext
    {
        CImporter&            Importer;
        const FImportRequest& Request;
    };

    // One step a project adds to an import, whose properties are settings that presets, rules and the import dialog edit.
    REFLECT()
    struct EDITOR_API SImportProcessor
    {
        GENERATED_BODY()

        virtual ~SImportProcessor() = default;

        // Raise it when the processor's output changes, so assets it shaped show as out of date.
        virtual uint32 GetVersion() const { return 1; }

        // Before any asset is built, where the importer's settings may still change.
        virtual void PreImport(FImportContext& Context) const { }

        // On parsed mesh data, before anything is built from it.
        virtual void PostParseMesh(FImportContext& Context, Import::Mesh::FMeshImportData& Data) const { }

        // On each asset the import created or replaced, before it is saved.
        virtual void PostImport(FImportContext& Context, CObject* Asset) const { }
    };

    // Drops source meshes and their placements whose node or mesh name matches a pattern.
    REFLECT(DisplayName = "Skip Meshes By Name")
    struct EDITOR_API SSkipMeshesProcessor : public SImportProcessor
    {
        GENERATED_BODY()

        // Wildcards such as *_noimp or *-col, matched against node and mesh names without case.
        PROPERTY(Editable)
        TVector<FString> Patterns = { "*-noimp", "*_noimp" };

        void PostParseMesh(FImportContext& Context, Import::Mesh::FMeshImportData& Data) const override;
    };

    // Sets the import scale so the whole source stands at a target height, for packs authored in unknown units.
    REFLECT(DisplayName = "Fit To Height")
    struct EDITOR_API SFitToHeightProcessor : public SImportProcessor
    {
        GENERATED_BODY()

        PROPERTY(Editable, ClampMin = "0.001", Units = "m")
        float TargetHeight = 1.8f;

        void PostParseMesh(FImportContext& Context, Import::Mesh::FMeshImportData& Data) const override;
    };
}
