#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPToolTypes.h"

#include "MCPPrefabTools.generated.h"

namespace Lumina
{
    REFLECT()
    enum class EPrefabInstanceAction : uint8
    {
        Resync,
        Detach,

        // Only report what the copy changed.
        List,

        // Write the changes into the prefab and save it, so every other copy follows.
        Apply,

        // Put the prefab's data back.
        Revert,
    };

    REFLECT()
    struct MCPEDITOR_API SListPrefabsParams
    {
        GENERATED_BODY()

        // Only prefabs whose name or path contains this. Empty lists all.
        PROPERTY()
        FString Contains;

        PROPERTY()
        int32 Limit = 50;

        // Matches to skip first, to page past Limit.
        PROPERTY()
        int32 Offset = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SListPrefabsResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SAssetInfo> Results;

        // How many matched before Limit was applied.
        PROPERTY()
        int32 Matched = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribePrefabParams
    {
        GENERATED_BODY()

        // Prefab GUID, from prefab.list.
        PROPERTY()
        FString Asset;
    };

    REFLECT()
    struct MCPEDITOR_API SPrefabEntityInfo
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        TVector<FString> Components;
    };

    REFLECT()
    struct MCPEDITOR_API SPrefabNodeInfo
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        FString StableID;

        // Empty for a root.
        PROPERTY()
        FString ParentStableID;

        // GUID of the prefab this node was placed from as part of a nested copy, or empty when it is this prefab's own.
        PROPERTY()
        FString NestedPrefab;

        // True for the root of a nested copy.
        PROPERTY()
        bool bNestedRoot = false;

        PROPERTY()
        TVector<FString> Components;

        // Class names of the entity scripts, then of any held while their class is not loaded.
        PROPERTY()
        TVector<FString> Scripts;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribePrefabResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        FString Path;

        PROPERTY()
        FString ClassName;

        PROPERTY()
        int32 EntityCount = 0;

        // Entities with no parent inside the prefab; usually one.
        PROPERTY()
        TVector<SPrefabEntityInfo> RootEntities;

        // GUID of the prefab this one is a variant of, or empty.
        PROPERTY()
        FString ParentPrefab;

        // Every entity, in no particular order.
        PROPERTY()
        TVector<SPrefabNodeInfo> Nodes;
    };

    REFLECT()
    struct MCPEDITOR_API SSpawnPrefabParams
    {
        GENERATED_BODY()

        // Prefab GUID, from prefab.list.
        PROPERTY()
        FString Asset;

        PROPERTY()
        SVector3Param Position;

        // Euler angles in degrees.
        PROPERTY()
        SVector3Param Rotation;

        // Uniform scale; 1 keeps the prefab's own.
        PROPERTY()
        float Scale = 1.0f;

        // Entity id to parent the instance under, or empty for the world root.
        PROPERTY()
        FString Parent;

        // Name for the spawned root; empty keeps the prefab's.
        PROPERTY()
        FString Name;
    };

    REFLECT()
    struct MCPEDITOR_API SSpawnPrefabResult
    {
        GENERATED_BODY()

        // Id of the spawned root.
        PROPERTY()
        FString Entity;

        PROPERTY()
        FString Name;
    };

    REFLECT()
    struct MCPEDITOR_API SCapturePrefabParams
    {
        GENERATED_BODY()

        // GUID of the prefab to overwrite.
        PROPERTY()
        FString Asset;

        // Root of the placed instance to capture.
        PROPERTY()
        FString Entity;
    };

    REFLECT()
    struct MCPEDITOR_API SCapturePrefabResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        PROPERTY()
        int32 EntityCount = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SCreatePrefabParams
    {
        GENERATED_BODY()

        // World entities to capture; nested picks fold into their selected ancestor. Ignored with VariantOf.
        PROPERTY()
        TVector<FString> Entities;

        // Content folder for a new prefab, /Game/Content by default. Ignored with VariantOf.
        PROPERTY()
        FString Folder;

        // Asset name. For a variant, empty means the parent's name plus _Variant.
        PROPERTY()
        FString Name;

        // GUID of a prefab to create a variant of, saved beside it.
        PROPERTY()
        FString VariantOf;
    };

    REFLECT()
    struct MCPEDITOR_API SCreatePrefabResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        PROPERTY()
        FString Guid;
    };

    REFLECT()
    struct MCPEDITOR_API SPrefabInstanceParams
    {
        GENERATED_BODY()

        PROPERTY()
        EPrefabInstanceAction Action = EPrefabInstanceAction::Resync;

        // Root of a placed instance.
        PROPERTY()
        FString Entity;

        // For Apply and Revert, only these changes, worded as List reports them. Empty means every one.
        PROPERTY()
        TVector<FString> Changes;
    };

    REFLECT()
    struct MCPEDITOR_API SPrefabInstanceResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bDone = false;

        // What the copy still changes from its prefab afterwards.
        PROPERTY()
        TVector<FString> Changes;
    };

    // Prefab assets, their contents, placed instances and captures.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CPrefabToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Work on a placed instance as the outliner's menu does. List what it changed, Apply that to the prefab, Revert it, Resync from the prefab or Detach.
        FUNCTION()
        static FString Instance(const SPrefabInstanceParams& Params, SPrefabInstanceResult& Result);

        // Save world entities as a new prefab, which they become a placed instance of. With VariantOf set, instead create a variant saved beside that prefab.
        FUNCTION()
        static FString Create(const SCreatePrefabParams& Params, SCreatePrefabResult& Result);

        // List prefab assets, with the GUID prefab.spawn takes.
        FUNCTION(ReadOnly)
        static FString List(const SListPrefabsParams& Params, SListPrefabsResult& Result);

        // Report what a prefab contains, meaning its root entities, their components and any parent variant.
        FUNCTION(ReadOnly)
        static FString Describe(const SDescribePrefabParams& Params, SDescribePrefabResult& Result);

        // Place an instance of a prefab in the open world, as one undo step.
        FUNCTION()
        static FString Spawn(const SSpawnPrefabParams& Params, SSpawnPrefabResult& Result);

        // Overwrite a prefab with a placed instance's entities, save it and refresh other instances. Edit a prefab by changing an instance and then capturing it.
        FUNCTION()
        static FString Capture(const SCapturePrefabParams& Params, SCapturePrefabResult& Result);
    };
}
