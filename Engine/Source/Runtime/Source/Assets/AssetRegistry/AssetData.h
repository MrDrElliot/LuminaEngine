#pragma once

#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "GUID/GUID.h"
#include "Memory/SmartPtr.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // Asset dependency edge kinds; the cooker honors these to decide traversal and shipping.
    enum class EDependencyType : uint8
    {
        // Always followed; target lands in the referrer's chunk (or one reachable from it).
        Hard         = 0,

        // Optional/async ref; followed only to mark reachable, chunk decided by target's own roots.
        Soft         = 1,

        // Discovered via script analysis; treated like Soft at cook time.
        Script       = 2,

        // Referrer owns target; forced into the same chunk, orphan delete needs parent ack.
        Owned        = 3,

        // Editor tooling reference (preview, thumbnail). Pruned in cook.
        EditorOnly   = 4,

        // Generated at runtime; recorded for diagnostics but not followed by cook.
        Generated    = 5,
    };

    RUNTIME_API FStringView LexToString(EDependencyType T);

    // Whether the referrer reads the target back as a live object, so it loads alongside. Editor state is only read where the editor runs.
    constexpr bool LoadsWithReferrer(EDependencyType T)
    {
        return T == EDependencyType::Hard || T == EDependencyType::Owned || (USING(WITH_EDITOR) && T == EDependencyType::EditorOnly);
    }

    // Per-asset cook flags; from REFLECT(Class, ...) metadata + per-asset overrides in the package header.
    enum class EAssetFlags : uint32
    {
        None         = 0,
        EditorOnly   = 1 << 0,  // Never enters cooked output.
        RuntimeOnly  = 1 << 1,  // Skipped during editor-mode registration.
        AlwaysCook   = 1 << 2,  // Implicit root; included even without inbound ref.
        NeverCook    = 1 << 3,  // Forbid cooking; report error if reached.
    };

    constexpr EAssetFlags operator|(EAssetFlags a, EAssetFlags b)
    {
        return static_cast<EAssetFlags>(static_cast<uint32>(a) | static_cast<uint32>(b));
    }
    constexpr EAssetFlags operator&(EAssetFlags a, EAssetFlags b)
    {
        return static_cast<EAssetFlags>(static_cast<uint32>(a) & static_cast<uint32>(b));
    }
    constexpr bool HasFlag(EAssetFlags Set, EAssetFlags F)
    {
        return (static_cast<uint32>(Set) & static_cast<uint32>(F)) != 0;
    }

    // One outbound edge; direct refs only (transitive closure is FCookGraph's job at cook time).
    struct FAssetDependency
    {
        FGuid           TargetGUID;
        EDependencyType Type = EDependencyType::Hard;

        bool operator==(const FAssetDependency& Other) const
        {
            return TargetGUID == Other.TargetGUID && Type == Other.Type;
        }
    };

    // A soft reference a property placed in a named bundle, loaded alongside its owner when that bundle is asked for.
    struct FAssetBundleEntry
    {
        FName Bundle;
        FGuid Target;
    };

    struct FAssetData
    {
        FGuid                       AssetGUID;
        FFixedString                Path;
        FName                       AssetName;
        FName                       AssetClass;

        // xxhash of raw .lasset bytes; skips re-extraction on unchanged files + cooker input fingerprint.
        uint64                      ContentHash    = 0;

        // Source mtime (unix-epoch nanos); cheap pre-check before hashing on each discovery pass.
        int64                       SourceMTimeNs  = 0;

        // Source size in bytes; with the mtime it lets discovery skip a file without reading it.
        uint64                      FileSize       = 0;

        EAssetFlags                 Flags          = EAssetFlags::None;

        // Direct outbound refs from the package ImportTable (reflection-typed where possible).
        TVector<FAssetDependency>   Dependencies;
        // Empty for almost every asset, so it costs nothing where no property names a bundle.
        TVector<FAssetBundleEntry>  Bundles;

        // Default-chunk hint from the owning plugin/project.
        FName                       OwnerChunk;

        // Plugin name for /<PluginName>/* content (empty for /Game and /Engine).
        FName                       OwningPlugin;

        // The class it was saved as is no longer registered, so it can never load and is only good for deleting.
        NODISCARD RUNTIME_API bool IsClassMissing() const;
    };

    // The registry never changes an entry once listed, so a holder keeps a stable snapshot however the registry moves on.
    using FAssetDataPtr = TSharedPtr<const FAssetData>;
}
