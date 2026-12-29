#include "RuntimePCH.h"
#include "ModuleManager.h"

#include "ModuleCompatibility.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Object/ObjectBase.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"

namespace Lumina
{
    namespace
    {
        // Frees the library unless a module starts from it, after dropping the types it queued, which point into it.
        struct FOpenLibrary
        {
            explicit FOpenLibrary(const FString& Path)
                : Handle(Platform::GetDLLHandle(UTF8_TO_TCHAR(*Path)))
            {}

            ~FOpenLibrary()
            {
                if (Handle != nullptr)
                {
                    RollbackPendingTypes(PendingTypes);
                    Platform::FreeDLLHandle(Handle);
                }
            }

            LE_NO_COPYMOVE(FOpenLibrary);

            void* Release() { return std::exchange(Handle, nullptr); }

            const int32 PendingTypes = SnapshotPendingTypes();
            void*       Handle;
        };
    }

    FModuleManager& FModuleManager::Get()
    {
        static FModuleManager Instance;
        return Instance;
    }

    bool FModuleManager::AddDLLSearchPath(const FString& Directory)
    {
        return DLLSearchPaths.WithLock([&](TVector<FString>& Paths)
        {
            if (Paths.Contains(Directory))
            {
                return false;
            }

            Paths.Add(Directory);
            return true;
        });
    }

    TVector<FString> FModuleManager::GetDLLSearchPaths() const
    {
        return DLLSearchPaths.WithLock([](const TVector<FString>& Paths) { return Paths; });
    }

    IModuleInterface* FModuleManager::LoadModule(const FName& Name, FStringView BinaryPath, FString& OutProblem)
    {
        // Starting it again would strand the first instance without a shutdown.
        if (const FLoadedModule* Loaded = Modules.FindByPredicate([&](const FLoadedModule& Module) { return Module.Name == Name; }))
        {
            return Loaded->Interface.get();
        }

        if (const ModuleInitFunc Factory = FindStaticFactory(Name))
        {
            return StartModule(Name, Factory, nullptr);
        }

        const FString Path(BinaryPath);
        if (!Paths::Exists(Path))
        {
            OutProblem = Format("has not been built, since {} does not exist", Path);
            return nullptr;
        }

        // Read from the manifest beside it, since loading a stale library already runs its constructors against the wrong layouts.
        OutProblem = FindStaleModule(Path);
        if (!OutProblem.IsEmpty())
        {
            return nullptr;
        }

        FOpenLibrary Library(Path);
        if (Library.Handle == nullptr)
        {
            OutProblem = "could not be loaded, since a library it needs is missing or does not match (the log names it)";
            return nullptr;
        }

        const auto GetSignature = Platform::LumGetProcAddress<ModuleABIFunc>(Library.Handle, "LuminaModuleABISignature");
        const auto Factory = Platform::LumGetProcAddress<ModuleInitFunc>(Library.Handle, "InitializeModule");
        if (GetSignature == nullptr || Factory == nullptr)
        {
            OutProblem = "has no IMPLEMENT_MODULE";
            return nullptr;
        }

        if (const FStringView Signature = GetSignature(); Signature != LUMINA_MODULE_ABI_SIGNATURE)
        {
            OutProblem = Format("was built as {}, and this engine is {}", Signature, LUMINA_MODULE_ABI_SIGNATURE);
            return nullptr;
        }

        return StartModule(Name, Factory, Library.Release());
    }

    IModuleInterface* FModuleManager::StartModule(const FName& Name, ModuleInitFunc Factory, void* Library)
    {
        IModuleInterface* Interface = Factory();

        // Listed first so a module it loads can find it, then moved behind whatever its startup loaded.
        Modules.Add(FLoadedModule{ Name, TUniquePtr<IModuleInterface>(Interface), Library });
        Interface->StartupModule();

        const int32 Index = Modules.IndexOfByPredicate([&](const FLoadedModule& Module) { return Module.Name == Name; });
        FLoadedModule Started = Move(Modules[Index]);
        Modules.RemoveAt(Index);
        SyncModuleImGui(Modules.AddGetRef(Move(Started)));

        LOG_INFO("[Module Manager] Started module {}", Name);
        FCoreDelegates::OnModuleLoaded.Broadcast();
        return Interface;
    }

    void FModuleManager::SyncModuleImGui(const FLoadedModule& Module) const
    {
        if (Module.Library == nullptr || ImGuiContextPtr == nullptr)
        {
            return;
        }

        using FSetupImGuiFunc = void (*)(void*, void*);
        if (const auto Setup = Platform::LumGetProcAddress<FSetupImGuiFunc>(Module.Library, "LuminaModuleSetupImGui"))
        {
            Setup(ImGuiContextPtr, ImPlotContextPtr);
        }
    }

    void FModuleManager::NotifyImGuiReady(void* InImGuiContext, void* InImPlotContext)
    {
        ImGuiContextPtr  = InImGuiContext;
        ImPlotContextPtr = InImPlotContext;

        for (const FLoadedModule& Module : Modules)
        {
            SyncModuleImGui(Module);
        }
    }

    void FModuleManager::AddStaticModuleFactory(const FName& Name, ModuleInitFunc Factory)
    {
        StaticModuleFactories.Emplace(Name, Factory);
    }

    ModuleInitFunc FModuleManager::FindStaticFactory(const FName& Name) const
    {
        for (const auto& [FactoryName, Factory] : StaticModuleFactories)
        {
            if (FactoryName == Name)
            {
                return Factory;
            }
        }

        for (const FStaticModuleRegistration* Node = FStaticModuleRegistration::Head; Node != nullptr; Node = Node->Next)
        {
            if (Name == FName(Node->Name))
            {
                return Node->Factory;
            }
        }
        return nullptr;
    }

    // Zero-initialized in BSS so it is valid before any registration constructor runs.
    FStaticModuleRegistration* FStaticModuleRegistration::Head = nullptr;

    FStaticModuleRegistration::FStaticModuleRegistration(const char* InName, ModuleInitFunc InFactory)
        : Name(InName)
        , Factory(InFactory)
        , Next(Head)
    {
        Head = this;
    }

    void FModuleManager::NotifyEngineShutdown()
    {
        for (int32 Index = Modules.Num() - 1; Index >= 0; --Index)
        {
            Modules[Index].Interface->OnEngineShutdown();
        }
    }

    void FModuleManager::UnloadAllModules()
    {
        while (!Modules.IsEmpty())
        {
            FLoadedModule Module = Modules.Pop();
            Module.Interface->ShutdownModule();
            Module.Interface.reset();

            if (Module.Library != nullptr)
            {
                Platform::FreeDLLHandle(Module.Library);
            }
            LOG_INFO("[Module Manager] Unloaded module {}", Module.Name);
        }
    }
}
