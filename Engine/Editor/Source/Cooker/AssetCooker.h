#pragma once

#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "TaskSystem/Generator.h"

namespace Lumina
{
    class FPackageSteps;

    struct FCookOptions
    {
        // Ships loose files as a folder beside the pak, which the game reads over it, so they can be edited in place.
        bool bExtractScriptsAsLooseFiles = false;

        // Absolute paths embedded at /Extras/<filename> in the cooked VFS.
        TVector<FString> ExtraFiles;

        // Absolute directories walked recursively; files land at /Extras/<dirname>/<relative>.
        TVector<FString> ExtraDirectories;

        // The project's own packaging steps, or null to cook without any.
        FPackageSteps* Steps = nullptr;
    };

    struct FCookChunkResult
    {
        FName   Chunk;        // FName("Main") for the default / shared content chunk.
        FString PakPath;      // Absolute path of the written .pak.
        int32   NumAssets   = 0;
        int32   NumExtras   = 0; // loose files, and for Main the engine resources, shaders, config, etc.
        int64   Bytes       = 0;
    };

    struct FCookResult
    {
        bool                      bSuccess        = false;
        int32                     NumAssetsCooked = 0;
        int32                     NumExtraFiles   = 0;
        TVector<FCookChunkResult> Chunks;          // one entry per written .pak
    };

    struct FCookStep
    {
        int32 AssetsDone  = 0;
        int32 AssetsTotal = 0;

        // Waiting on other threads, so resuming at once gains nothing.
        bool  bWaiting    = false;
    };

    class FCookCache;
    class FPackageLog;
    class FPakWriter;
    struct FCookNode;

    // Most packages only lose their thumbnail, which needs no load, so they cook in parallel and only the rest are loaded and saved. Yields how many are done.
    EDITOR_API TGenerator<int32> BundleChunkAssets(FPakWriter& Writer, TVector<const FCookNode*> Nodes, FCookCache& Cache, FPackageSteps* Steps, FCookResult& Result, FPackageLog& Log);

    // Sidecars, script sources, IDE state, build output, project files and source-control markers, none of which a game reads.
    EDITOR_API bool IsDevelopmentOnlyGameFile(FStringView VirtualPath);

    // Deletes this package's paks from a folder unless named in Keep, since the game mounts every pak it finds.
    EDITOR_API void RemoveStalePaks(FStringView Directory, FStringView PakStem, const TVector<FString>& Keep, FPackageLog& Log);

    // Where the cook of PakPath keeps a record with the project, so the shipped folder holds only what the game reads.
    EDITOR_API FString GetCookRecordPath(FStringView ProjectDirectory, FStringView PakPath, FStringView Suffix);

    // The project icon re-encoded as PNG, with one warning when it is set but missing or undecodable.
    EDITOR_API bool EncodeProjectIcon(FStringView IconPath, TVector<uint8>& OutPng, FPackageLog& Log);

    // The cooked settings point the game here, and the packager stamps the exe from the record beside the pak's contents list.
    inline constexpr FStringView CookedProjectIconPath = "/Engine/ProjectIcon.png";
    inline constexpr FStringView ProjectIconRecordSuffix = ".icon.png";

    inline constexpr FStringView kNothingToCook = "Nothing in this project is marked to ship. Set a startup map or a cook root under Project Settings, Maps, "
        "declare CookRoots in a plugin's .lplugin, or put assets in a REFLECT(Group = ...) class.";

    // Reachability-driven cooker seeded from FEngine::GetCookRoots(), where only .lasset reachable via FAssetData::Dependencies enters a PAK.
    class EDITOR_API FAssetCooker
    {
    public:
        // Resumed on the main thread until it ends, so the editor keeps drawing. Fails when Log holds an error, having written the paks and listed everything that is wrong with them.
        static TGenerator<FCookStep> Cook(FString OutputPakPath, FCookOptions Options, FPackageLog& Log, FCookResult& Result);
    };
}
