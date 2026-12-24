#pragma once

#include "Tools/Import/Formats/FbxFile.h"
#include "Tools/Import/MeshImporter.h"
#include "FBXImporter.generated.h"

namespace Lumina
{
    REFLECT()
    class EDITOR_API CFBXImporter : public CMeshImporter
    {
        GENERATED_BODY()
    public:

        /**
         * Collapse meshes whose geometry and material assignment are identical into one asset. FBX scenes
         * routinely carry a separate mesh per placed object even when the geometry is shared.
         */
        PROPERTY(Editable, Category = "Deduplication")
        bool bDeduplicateMeshes = true;

        /** Collapse materials whose parameters and texture bindings are identical into one asset. */
        PROPERTY(Editable, Category = "Deduplication")
        bool bDeduplicateMaterials = true;

        FStringView GetImporterDisplayName() const override { return "FBX"; }

        void GetSupportedExtensions(TVector<FStringView>& OutExtensions) const override
        {
            OutExtensions.Add({ ".fbx" });
        }

        // Embedded image payloads are views into the parsed file, so it outlives ParseMeshSource until commit or cancel.
        void ReleaseSourceData() override;

    protected:

        bool ParseMeshSource(const FImportRequest& Request, Import::Mesh::FMeshImportData& OutData, FString& OutError, FScopedSlowTask* Progress) override;

    private:

        TUniquePtr<Import::FFbxFile> SourceFile;
    };
}
