#pragma once

#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Renderer/MeshData.h"
#include "Tools/Import/SourceScene.h"

namespace Lumina
{
    class FScopedSlowTask;
}

namespace Lumina::Import
{
    // The key two source meshes share when they hold the same geometry and materials.
    using FSourceKey = TVector<uint32>;

    struct FSourceKeyHash
    {
        uint64 operator()(const FSourceKey& Key) const { return Containers::HashBytes(Key.GetData(), static_cast<size_t>(Key.Num()) * sizeof(uint32)); }
    };

    // Raw with the characters a path or an extension would claim replaced, so it can be part of an asset name.
    FFixedString CleanSourceName(FStringView Raw);

    // Name, or something like Bone_3 for a part the source left unnamed.
    FName SourceNameOr(FStringView Name, const char* Kind, uint32 Index);

    // Assembles the FMeshImportData of one source file. A format hands over images, materials, nodes and meshes by their index in the file, and naming, deduplication and the geometry pass happen here.
    class FSourceSceneBuilder
    {
    public:

        FSourceSceneBuilder(Mesh::FMeshImportData& InData, FStringView SourcePath, FScopedSlowTask* InProgress);

        NODISCARD FStringView SourceName() const { return Name; }
        NODISCARD FFixedString PathBesideSource(FStringView Relative) const;

        // The name of something the source left unnamed, such as Chair_Mat3.
        NODISCARD FFixedString UnnamedSource(FStringView Kind, int32 Index) const;

        void Step(float Work, FStringView Message) const;

        // The index of Image in the scene, which is an earlier one when both have the same key.
        int32 AddImage(Mesh::FSourceImage&& Image);

        // Called once per material of the source, in order, so that MaterialSlot can translate its index.
        void AddMaterial(Mesh::FMeshImportMaterial&& Material, bool bDeduplicate);
        NODISCARD int16 MaterialSlot(int32 SourceMaterial) const;

        int32 AddNode(Mesh::FSourceSceneNode&& Node);
        void PlaceMesh(int32 Node, int32 SourceMesh, const FMatrix4& World);

        // A node that already places a mesh gets the light as a child, since a node holds one of the two.
        void AddLight(int32 Node, FName LightName, Mesh::ESourceNodeKind Kind, const Mesh::FSourceLight& Light);

        // Ends the scene graph and settles which source meshes to build. A file whose nodes place none still imports them all.
        void FinishScene(int32 SourceMeshCount, bool bDeduplicateMeshes, TFunctionRef<void(int32 SourceMesh, FSourceKey& Key)> WriteKey);

        // The source meshes to build, one for each slot.
        NODISCARD const TVector<int32>& UniqueMeshes() const { return SlotToMesh; }

        // The first scene node that places a unique mesh, or kIndexNone when none does.
        NODISCARD int32 FirstPlacement(int32 SourceMesh) const;

        // Runs Build for every unique mesh in parallel, and keeps whichever of its two resources got vertices.
        void BuildMeshes(TFunctionRef<FStringView(int32 SourceMesh)> NameOf,
                         TFunctionRef<void(int32 SourceMesh, FStringView MeshName, FMeshResource& Static, FMeshResource& Skinned)> Build);

    private:

        struct FQueuedLight
        {
            int32                 Parent;
            FName                 Name;
            Mesh::ESourceNodeKind Kind;
            Mesh::FSourceLight    Light;
        };

        void MarkImageRoles(const Mesh::FMeshImportMaterial& Material);

        Mesh::FMeshImportData&                      Data;
        FStringView                                 Name;
        FStringView                                 Directory;
        FScopedSlowTask*                            Progress;

        THashMap<FFixedString, int32>               ImageByKey;
        THashMap<FSourceKey, int32, FSourceKeyHash> MaterialByKey;
        TVector<int32>                              SourceToMaterial;
        TVector<FQueuedLight>                       QueuedLights;
        TVector<int32>                              SlotToMesh;
    };
}
