#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Core/Module/ModuleCompatibility.h"
#include "Core/Module/ModuleInterface.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Plugin/Plugin.h"
#include "Core/Plugin/PluginManager.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "ScopedTempMountTestUtil.h"

using namespace Lumina;

namespace
{
    struct FNamedModule : IModuleInterface
    {
        ~FNamedModule() override = default;
        void OnEngineShutdown() override { Told->Add(Name); }
        void ShutdownModule() override { Unloaded->Add(Name); }

        FString           Name;
        TVector<FString>* Told     = nullptr;
        TVector<FString>* Unloaded = nullptr;
    };

    IModuleInterface* MakeNamedModule() { return Memory::New<FNamedModule>(); }

    FString EngineManifestPath()
    {
        return Paths::Parent(Platform::GetCurrentProcessPath()) + "/Lumina" LUMINA_BINARY_SUFFIX ".modules";
    }

    FPlugin MakePlugin(const char* Name, TVector<FPluginDependency> Dependencies = {}, int32 Version = 1)
    {
        FPluginDescriptor Descriptor;
        Descriptor.Name = Name;
        Descriptor.Version = Version;
        Descriptor.Dependencies = Move(Dependencies);
        return FPlugin(Move(Descriptor), FString(), FString());
    }

    FPluginDependency Needs(const char* Name, int32 Version = 0, bool bOptional = false)
    {
        FPluginDependency Dependency;
        Dependency.Name = Name;
        Dependency.Version = Version;
        Dependency.bOptional = bOptional;
        return Dependency;
    }

    TVector<FString> NamesOf(const TVector<FPlugin*>& Plugins)
    {
        TVector<FString> Names;
        for (const FPlugin* Plugin : Plugins)
        {
            Names.Emplace(Plugin->GetName());
        }
        return Names;
    }
}

TEST(ModuleOrder, ModulesShutDownNewestFirst)
{
    FModuleManager Manager;
    FString Problem;
    TVector<FString> Told;
    TVector<FString> Unloaded;
    for (const char* Name : { "OrderPlugin", "OrderGame", "OrderLate" })
    {
        Manager.AddStaticModuleFactory(Name, &MakeNamedModule);
        FNamedModule* Module = static_cast<FNamedModule*>(Manager.LoadModule(Name, {}, Problem));
        ASSERT_NE(Module, nullptr);
        Module->Name = Name;
        Module->Told = &Told;
        Module->Unloaded = &Unloaded;

        // Loading one again hands back the same module and keeps its place.
        EXPECT_EQ(Manager.LoadModule(Name, {}, Problem), Module);
    }

    const TVector<FString> NewestFirst = { "OrderLate", "OrderGame", "OrderPlugin" };
    Manager.NotifyEngineShutdown();
    EXPECT_EQ(Told, NewestFirst);
    EXPECT_TRUE(Unloaded.IsEmpty());
    Manager.UnloadAllModules();
    EXPECT_EQ(Unloaded, NewestFirst);
    EXPECT_TRUE(Problem.IsEmpty());
}

TEST(ModuleOrder, AMissingLibraryIsReportedAsUnbuilt)
{
    FModuleManager Manager;
    FString Problem;
    EXPECT_EQ(Manager.LoadModule("Absent", "C:/Nowhere/Absent.dll", Problem), nullptr);
    EXPECT_EQ(Problem, FString("has not been built, since C:/Nowhere/Absent.dll does not exist"));
}

TEST(ModuleOrder, OnlyABinaryBuiltAgainstThisEngineIsCurrent)
{
    // The running suite is current by definition, or it would have refused to start.
    FString Manifest;
    ASSERT_TRUE(Filesystem::ReadFile(Manifest, EngineManifestPath()));

    const TestUtil::FScopedTempMount Folder("/ModuleManifestTests", "LuminaModuleManifestTests");
    const auto FindStale = [&Folder](FStringView Module) { return FindStaleModule(Paths::Combine(Folder.Dir, Paths::MakeModuleFileName(Module))); };
    EXPECT_NE(FindStale("Runtime").Find("no record"), Constants::kIndexNone);

    const FString Copy = Folder.Dir + "/Lumina" LUMINA_BINARY_SUFFIX ".modules";
    ASSERT_TRUE(FileHelper::SaveStringToFile(Manifest, Copy));
    EXPECT_EQ(FindStale("Runtime"), FString());
    EXPECT_NE(FindStale("Harbor").Find("an unknown build"), Constants::kIndexNone);

    ASSERT_TRUE(FileHelper::SaveStringToFile(R"({ "Modules": { "Harbor": "older" } })", Copy));
    EXPECT_NE(FindStale("Harbor").Find("needs building again (older, and the engine is"), Constants::kIndexNone);
}

// A project named event was refused, since an engine name spelled Event had come first.
TEST(ModuleOrder, AModuleIsLookedUpAsItsFileIsSpelled)
{
    const TestUtil::FScopedTempMount Folder("/ModuleSpellingTests", "LuminaModuleSpellingTests");
    ASSERT_TRUE(FileHelper::SaveStringToFile(R"({ "Modules": { "spelledlow": "older" } })", Folder.Dir + "/Lumina" LUMINA_BINARY_SUFFIX ".modules"));
    const FFixedString Library = Paths::Combine(Folder.Dir, Paths::MakeModuleFileName("spelledlow"));
    ASSERT_TRUE(FileHelper::SaveStringToFile("not a library", Library));

    const FName FirstSpelling("SpelledLow");
    FModuleManager Manager;
    FString Problem;
    EXPECT_EQ(Manager.LoadModule(FName("spelledlow"), Library, Problem), nullptr);
    EXPECT_NE(Problem.Find("(older, and the engine is"), Constants::kIndexNone) << *Problem << *FirstSpelling.ToString();
}

TEST(ModuleOrder, PluginsComeAfterWhatTheyNeed)
{
    FPlugin Weapons = MakePlugin("Weapons", { Needs("Inventory"), Needs("Effects", 0, true), Needs("Absent", 0, true) });
    FPlugin Inventory = MakePlugin("Inventory", { Needs("Items") });
    FPlugin Items = MakePlugin("Items");
    FPlugin Effects = MakePlugin("Effects");

    TVector<FPluginLoadFailure> Failures;
    const TVector<FString> Order = NamesOf(OrderPluginsForLoad({ &Weapons, &Inventory, &Items, &Effects }, Failures));
    EXPECT_TRUE(Failures.IsEmpty());
    EXPECT_EQ(Order, (TVector<FString>{ "Items", "Effects", "Inventory", "Weapons" }));
}

TEST(ModuleOrder, AMissingOrOldDependencySkipsEverythingAboveIt)
{
    FPlugin Items = MakePlugin("Items", {}, 1);
    FPlugin Inventory = MakePlugin("Inventory", { Needs("Items", 2) });
    FPlugin Weapons = MakePlugin("Weapons", { Needs("Inventory") });
    FPlugin Sound = MakePlugin("Sound");

    TVector<FPluginLoadFailure> Failures;
    const TVector<FString> Order = NamesOf(OrderPluginsForLoad({ &Items, &Inventory, &Weapons, &Sound }, Failures));
    EXPECT_EQ(Order, (TVector<FString>{ "Items", "Sound" }));
    ASSERT_EQ(Failures.Num(), 2);
    EXPECT_EQ(Failures[0].Plugin, FString("Inventory"));
    EXPECT_NE(Failures[0].Reason.Find("version 2 of Items and found version 1"), Constants::kIndexNone);
    EXPECT_EQ(Failures[1].Plugin, FString("Weapons"));
    EXPECT_NE(Failures[1].Reason.Find("needs Inventory, which is missing"), Constants::kIndexNone);
}

TEST(ModuleOrder, ACycleStillLoadsEveryPlugin)
{
    FPlugin First = MakePlugin("First", { Needs("Second") });
    FPlugin Second = MakePlugin("Second", { Needs("First") });
    FPlugin Alone = MakePlugin("Alone");
    TVector<FPluginLoadFailure> Failures;
    EXPECT_EQ(NamesOf(OrderPluginsForLoad({ &First, &Second, &Alone }, Failures)), (TVector<FString>{ "Alone", "First", "Second" }));
    EXPECT_TRUE(Failures.IsEmpty());
}
