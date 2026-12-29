#pragma once

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "GUID/GUID.h"
#include "ContentPacks.generated.h"

namespace Lumina::VFS
{
    class IFileSystem;
}

namespace Lumina
{
    class FArchive;

    // What a pack carries beside its content, so a game can refuse one it cannot use and list the assets of one it can.
    struct RUNTIME_API FContentPackListing
    {
        static constexpr FStringView kPath = "/Pack/AssetRegistry.bin";

        // The engine and shaders it was cooked for, since a game compiles nothing and reads no newer format.
        int32          FileVersion = 0;
        uint64         ShaderTemplateHash = 0;

        // Assets of the game itself that the pack cannot load without.
        TVector<FGuid> Needs;

        FAssetListing  Contents;

        static void Write(FArchive& Ar, TVector<FGuid> Needs, const THashSet<FGuid>& Shipped, const TFunction<bool(FStringView)>& ShipsTextFile);
        NODISCARD bool Read(FArchive& Ar);
    };

    // The packs mounted right now, in the order they were. Main thread only.
    class RUNTIME_API FContentPacks
    {
    public:

        bool Mount(const FString& Name);
        bool Unmount(const FString& Name);
        bool IsMounted(const FString& Name) const { return Find(Name) != nullptr; }

        TVector<FString> GetMounted() const;
        TVector<FString> GetAvailable() const;
        TVector<FString> GetAssets(const FString& Name) const;

    private:

        struct FPack
        {
            FString                          Name;
            FAssetListing                    Contents;
            FAssetListing                    Replaced;
            TVector<const VFS::IFileSystem*> Systems;
        };

        const FPack* Find(const FString& Name) const;

        TVector<FPack> Packs;
    };

    // Cooked content a game loads while it runs, such as DLC or a mod. A pack is named by its file in the package's Packs folder, or given as the path of any .pak.
    namespace ContentPacks
    {
        // Its assets can be loaded from here on, and win over any at the same path. False, with the reason logged, when this game cannot use the pack or an asset it replaces is in use.
        FUNCTION()
        RUNTIME_API bool Mount(const FString& Name);

        // False, with the reason logged, while anything in the pack is still in use.
        FUNCTION()
        RUNTIME_API bool Unmount(const FString& Name);

        FUNCTION()
        RUNTIME_API bool IsMounted(const FString& Name);

        FUNCTION()
        RUNTIME_API TVector<FString> GetMounted();

        // The packs that shipped or were added to the Packs folder since, mounted or not.
        FUNCTION()
        RUNTIME_API TVector<FString> GetAvailable();

        // The path of every asset a mounted pack holds.
        FUNCTION()
        RUNTIME_API TVector<FString> GetAssets(const FString& Name);
    }
}
