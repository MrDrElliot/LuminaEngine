#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Core/Module/ModuleInterface.h"
#include "Core/Module/ModuleManager.h"
#include "Core/Plugin/Plugin.h"
#include "Core/Plugin/PluginManager.h"

using namespace Lumina;

namespace
{
    struct FNamedModule : IModuleInterface
    {
        ~FNamedModule() override = default;
        void ShutdownModule() override { Unloaded->Add(Name); }

        FString           Name;
        TVector<FString>* Unloaded = nullptr;
    };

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

TEST(ModuleOrder, ModulesUnloadNewestFirst)
{
    FModuleManager Manager;
    TVector<FString> Unloaded;
    for (const char* Name : { "OrderPlugin", "OrderGame", "OrderTool", "OrderLate" })
    {
        Manager.AddStaticModuleFactory(Name, []() -> IModuleInterface* { return Memory::New<FNamedModule>(); });
        FNamedModule* Module = static_cast<FNamedModule*>(Manager.LoadModule(Name));
        ASSERT_NE(Module, nullptr);
        Module->Name = Name;
        Module->Unloaded = &Unloaded;
    }

    // Loading one again keeps its place, and unloading one alone drops it from the order.
    EXPECT_NE(Manager.LoadModule("OrderPlugin"), nullptr);
    EXPECT_TRUE(Manager.UnloadModule("OrderTool"));
    Manager.UnloadAllModules();
    EXPECT_EQ(Unloaded, (TVector<FString>{ "OrderTool", "OrderLate", "OrderGame", "OrderPlugin" }));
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
