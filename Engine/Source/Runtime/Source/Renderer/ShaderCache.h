#pragma once

#include "Shader.h"
#include "Containers/Vector.h"
#include "Containers/String.h"

namespace Lumina
{
    // Compiled shaders kept in the engine's derived data, or in the pak of a packaged game.
    namespace FShaderCache
    {
        constexpr auto kShaderCacheVersion = 3;

        // The cache version with the compiler's release folded in, so a Slang upgrade misses every entry it did not build.
        uint64 GetCompilerSeed();

        // A key covers the text of the shader and everything it includes. Zero means the result must not be cached.
        RUNTIME_API uint64 MakeFileKey(FStringView ShaderVirtualPath, const TVector<FString>& Defines, const TVector<FString>& SearchRoots, FStringView EntryPoint);

        // A generated source has no file of its own, so TemplateVirtualPath says where its relative includes start.
        uint64 MakeSourceKey(FStringView Source, const TVector<FString>& Defines, const TVector<FString>& SearchRoots, FStringView TemplateVirtualPath, FStringView EntryPoint);

        bool Load(uint64 Key, FShaderHeader& OutHeader);
        void Save(const FShaderHeader& Header);

        // Where a packaged game finds the shader it would otherwise compile.
        RUNTIME_API FString GetCookedPath(uint64 Key);

        // The bytes a cook ships for a cached shader, without the debug info the editor compiles in.
        RUNTIME_API bool EncodeForCook(uint64 Key, TVector<uint8>& OutBytes);
    }
}
