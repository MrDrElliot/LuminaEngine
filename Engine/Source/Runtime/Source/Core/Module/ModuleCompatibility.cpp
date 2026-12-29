#include "RuntimePCH.h"
#include "ModuleCompatibility.h"

#include "Core/Json/Json.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"

namespace Lumina
{
    namespace
    {
        // Taken from the file, which is spelled as its rules spell it, where an FName keeps the first spelling anything used.
        FStringView GetModuleName(FStringView BinaryPath)
        {
            constexpr FStringView kPrefix = LUMINA_SHAREDLIB_PREFIX_NAME;
            constexpr FStringView kSuffix = LUMINA_BINARY_SUFFIX;

            FStringView Name = VFS::FileName(BinaryPath, true);
            if (!Name.EndsWith(kSuffix))
            {
                return {};
            }
            Name = Name.LeftChop(kSuffix.Len());
            return BinaryPath.EndsWith(LUMINA_SHAREDLIB_EXT_NAME) && Name.StartsWith(kPrefix) ? Name.Mid(kPrefix.Len()) : Name;
        }

        // False with no manifest beside the binary, as in a packaged game.
        bool ReadBuildId(FStringView BinaryPath, FString& OutBuildId)
        {
            FString Text;
            FJsonValue Manifest;
            if (!Filesystem::ReadFile(Text, Paths::Parent(BinaryPath) + "/Lumina" LUMINA_BINARY_SUFFIX ".modules") || !FJsonValue::Parse(Text.View(), Manifest))
            {
                return false;
            }

            const FJsonValue& Entry = Manifest["Modules"][GetModuleName(BinaryPath)];
            OutBuildId = Entry.IsString() ? FString(Entry.AsString()) : FString("an unknown build");
            return true;
        }

        FString CompareWithEngine(FStringView BuildId)
        {
            FString EngineBuildId;
            if (!ReadBuildId(Platform::GetRuntimeModulePath(), EngineBuildId) || EngineBuildId == BuildId)
            {
                return {};
            }
            return Format("was built against other engine headers or feature switches and needs building again ({}, and the engine is {})", BuildId, EngineBuildId);
        }
    }

    FString FindStaleModule(FStringView LibraryPath)
    {
        FString BuildId = "no record";
        ReadBuildId(LibraryPath, BuildId);
        return CompareWithEngine(BuildId);
    }

    FString FindStaleProgram()
    {
        #ifndef LUMINA_MONOLITHIC
        // Only the build tool's own name carries the suffix, so a packaged game under its project's name is not looked up.
        const FString Program = Platform::GetCurrentProcessPath();
        FString BuildId;
        if (!GetModuleName(Program).IsEmpty() && ReadBuildId(Program, BuildId))
        {
            return CompareWithEngine(BuildId);
        }
        #endif
        return {};
    }
}
