#pragma once

#include "ModuleAPI.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"

namespace Lumina
{
    class CStruct;
}

namespace Lumina::PrefabOverride
{
    /** Path recorded for a component that exposes no reflected leaf of its own (its state lives in a custom
     *  StructOps serializer). Such a component is overridden as one atomic value. */
    RUNTIME_API const FName& WholeValuePath();

    // A leaf path stored before a property was renamed, spelled with the current names through each property's Aliases.
    RUNTIME_API FName CanonicalPath(const FName& ComponentType, const FName& Path);

    // Whether Path goes through an item of a list that Value's list is too short to have.
    RUNTIME_API bool NamesMissingItem(CStruct* Struct, const void* Value, const FName& Path);

    // The list whose length Path records, or no name when it records something else.
    RUNTIME_API FName ListOfItemCount(const FName& Path);

    /** Recursively diff a reflected component instance against its prefab baseline, emitting the
     *  delimiter-joined path ("Top" or "Nested.Field") of every serializable leaf that differs.
     *  Nested structs with reflected fields recurse and so do lists, as "List[2]", "List[2].Field" and
     *  "List.$Num" for the length. Other containers and opaque structs (math types, StructOps-only) are atomic leaves. */
    RUNTIME_API void CollectOverriddenLeaves(CStruct* Struct, const void* Instance, const void* Prefab, TVector<FName>& OutPaths);

    /** Copy prefab -> instance for every serializable leaf whose path is NOT in OverriddenPaths,
     *  preserving overridden leaves. Recurses structs so non-overridden siblings of an overridden
     *  nested field still propagate. */
    RUNTIME_API void ApplyInheritedLeaves(CStruct* Struct, void* Instance, const void* Prefab, const THashSet<FName>& OverriddenPaths);

    /** The mirror of ApplyInheritedLeaves: copies Authored -> Dest for ONLY the leaves in OverriddenPaths,
     *  leaving everything else as the caller left it. Resolving a variant onto inherited data. */
    RUNTIME_API void ApplyOverriddenLeaves(CStruct* Struct, void* Dest, const void* Authored, const THashSet<FName>& OverriddenPaths);
}
