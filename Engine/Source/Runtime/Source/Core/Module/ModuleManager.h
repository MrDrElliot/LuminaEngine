#pragma once

#include "ModuleInterface.h"
#include "Containers/Pair.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Core/Threading/Mutex.h"
#include "Memory/Memory.h"
#include "Memory/SmartPtr.h"


#if defined(WITH_EDITOR) && WITH_EDITOR
    #define LUMINA_MODULE_ABI_PLATFORM "Editor"
#elif defined(WITH_SERVER) && WITH_SERVER
    #define LUMINA_MODULE_ABI_PLATFORM "Server"
#else
    #define LUMINA_MODULE_ABI_PLATFORM "Game"
#endif

#define LUMINA_MODULE_ABI_STR2(x) #x
#define LUMINA_MODULE_ABI_STR(x)  LUMINA_MODULE_ABI_STR2(x)

#if defined(_MSC_VER)
    #define LUMINA_MODULE_ABI_COMPILER "MSC" LUMINA_MODULE_ABI_STR(_MSC_VER)
#elif defined(__clang__)
    #define LUMINA_MODULE_ABI_COMPILER "CLANG" LUMINA_MODULE_ABI_STR(__clang_major__)
#elif defined(__GNUC__)
    #define LUMINA_MODULE_ABI_COMPILER "GCC" LUMINA_MODULE_ABI_STR(__GNUC__)
#else
    #define LUMINA_MODULE_ABI_COMPILER "UNKNOWNCC"
#endif

#if defined(_LIBCPP_VERSION)
    #define LUMINA_MODULE_ABI_STDLIB "LIBCXX"
#elif defined(__GLIBCXX__)
    #define LUMINA_MODULE_ABI_STDLIB "GLIBCXX" LUMINA_MODULE_ABI_STR(_GLIBCXX_USE_CXX11_ABI)
#elif defined(_MSVC_STL_VERSION)
    #define LUMINA_MODULE_ABI_STDLIB "MSSTL"
#else
    #define LUMINA_MODULE_ABI_STDLIB "UNKNOWNSTL"
#endif

// Covers configuration and toolchain, while the BuildId in the build tool's .modules manifest covers engine headers.
#define LUMINA_MODULE_ABI_SIGNATURE                              \
    "LMABI"                                                      \
    "|" LUMINA_BINARY_SUFFIX                                     \
    "|" LUMINA_MODULE_ABI_PLATFORM                               \
    "|" LUMINA_MODULE_ABI_COMPILER                               \
    "|" LUMINA_MODULE_ABI_STDLIB


// IMPLEMENT_MODULE exports InitializeModule when modular and registers an FStaticModuleRegistration when LUMINA_MONOLITHIC.
#ifdef LUMINA_MONOLITHIC

#define IMPLEMENT_MODULE(ModuleClass, ModuleName)                                           \
    namespace {                                                                             \
        Lumina::IModuleInterface* Z_LuminaStaticInit()                                      \
        {                                                                                   \
            return Lumina::Memory::New<ModuleClass>();                                      \
        }                                                                                   \
        const Lumina::FStaticModuleRegistration                                             \
            Z_LuminaStaticReg(ModuleName, &Z_LuminaStaticInit);                             \
    }                                                                                       \
    static_assert(true, "IMPLEMENT_MODULE consumes the semicolon at the call site")

#else

// Set by the build rules for a module that lists ImGui, which has its own copy of it and needs the engine's context.
#if defined(LUMINA_DRAWS_IMGUI)
#include "Tools/UI/ImGui/ImGuiModule.h"
#else
#define LUMINA_MODULE_IMGUI() static_assert(true, "")
#endif

#define IMPLEMENT_MODULE(ModuleClass, ModuleName)                                           \
    LUMINA_MODULE_IMGUI();                                                                  \
    extern "C" DLL_EXPORT const char* LuminaModuleABISignature()                            \
    {                                                                                       \
        return LUMINA_MODULE_ABI_SIGNATURE;                                                 \
    }                                                                                       \
    extern "C" DLL_EXPORT Lumina::IModuleInterface* InitializeModule()                      \
    {                                                                                       \
        return Lumina::Memory::New<ModuleClass>();                                          \
    }                                                                                       \
    static_assert(true, "IMPLEMENT_MODULE consumes the semicolon at the call site")

#endif


namespace Lumina
{
    using ModuleInitFunc = IModuleInterface* (*)();
    // ABI guard export (see LUMINA_MODULE_ABI_SIGNATURE); returns a static string, ABI-safe to call.
    using ModuleABIFunc = const char* (*)();

    // Monolithic-build registration that links itself into an intrusive list, touching no runtime state since static-init order is undefined.
    struct RUNTIME_API FStaticModuleRegistration
    {
        const char*                       Name;
        ModuleInitFunc                    Factory;
        FStaticModuleRegistration*        Next;

        FStaticModuleRegistration(const char* InName, ModuleInitFunc InFactory);

        // Lives in BSS so it is valid before any constructor runs.
        static FStaticModuleRegistration* Head;
    };

    class FModuleManager
    {
    public:

        RUNTIME_API static FModuleManager& Get();

        // Starts the module linked into this program under Name, or else the library at BinaryPath. Null leaves the reason in OutProblem, worded to follow the name.
        RUNTIME_API IModuleInterface* LoadModule(const FName& Name, FStringView BinaryPath, FString& OutProblem);

        // Newest first, so a module still has everything it was loaded on top of.
        RUNTIME_API void NotifyEngineShutdown();
        RUNTIME_API void UnloadAllModules();

        // For a host that links a module in without IMPLEMENT_MODULE.
        RUNTIME_API void AddStaticModuleFactory(const FName& Name, ModuleInitFunc Factory);

        // ImGui is a static library, so each module that draws has its own context and allocator globals.
        RUNTIME_API void NotifyImGuiReady(void* InImGuiContext, void* InImPlotContext);

        // False when Directory is already on the list.
        RUNTIME_API bool AddDLLSearchPath(const FString& Directory);
        RUNTIME_API TVector<FString> GetDLLSearchPaths() const;

    private:

        struct FLoadedModule
        {
            FName                        Name;
            TUniquePtr<IModuleInterface> Interface;
            // Null for a module linked into the program.
            void*                        Library = nullptr;
        };

        IModuleInterface* StartModule(const FName& Name, ModuleInitFunc Factory, void* Library);
        void SyncModuleImGui(const FLoadedModule& Module) const;
        ModuleInitFunc FindStaticFactory(const FName& Name) const;

        // In the order they finished starting, so a module that loads another counts as newer.
        TVector<FLoadedModule> Modules;
        TVector<TPair<FName, ModuleInitFunc>> StaticModuleFactories;
        TMutex<TVector<FString>> DLLSearchPaths;

        // Opaque to keep ImGui out of this header, and null until NotifyImGuiReady.
        void* ImGuiContextPtr  = nullptr;
        void* ImPlotContextPtr = nullptr;
    };
}
