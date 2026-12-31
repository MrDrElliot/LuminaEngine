#pragma once

#include <gtest/gtest.h>

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectReinstancer.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "Scripting/ScriptStruct.h"
#include "Scripting/ScriptableObject.h"

namespace ScriptTest
{
    // Runs C# source through the real compiler and every native stage, as a reload in the editor does.
    class FScriptSourceTest : public ::testing::Test
    {
    public:

        static void SetUpTestSuite()
        {
            Lumina::Paths::InitializePaths();
            Lumina::DotNet::Initialize();
        }

        static void TearDownTestSuite()
        {
            if (Lumina::DotNet::IsInitialized())
            {
                LoadScripts(Lumina::FString());
                Lumina::DotNet::Shutdown();
            }
        }

    protected:

        void SetUp() override
        {
            if (!Lumina::DotNet::IsInitialized())
            {
                GTEST_SKIP() << "the managed host did not start in this process";
            }
            Lumina::RegisterPendingTypes();
        }

        static bool LoadScripts(const Lumina::FString& Source)
        {
            using namespace Lumina;
            using FLoadSourceFn = int32(*)(const char*, int32);

            auto* Load = (FLoadSourceFn)DotNet::ResolveManagedExport("Test_LoadScriptSource");
            if (Load == nullptr)
            {
                return false;
            }
            Scripting::RegisterBuiltInManagedTypeStages();
            Scripting::FManagedTypeRegistry::Get().PreUnloadAll();
            if (Load(*Source, Source.Len()) != 0)
            {
                Scripting::FManagedTypeRegistry::Get().UnloadAbortedAll();
                return false;
            }
            TVector<Scripting::FManagedTypeDefinition> Definitions;
            TVector<Scripting::FManagedTypeAlias> Aliases;
            DotNet::GatherManagedTypeDefinitions(Definitions, Aliases);
            Scripting::FManagedTypeRegistry::Get().CompileAll(Definitions, Aliases);
            Scripting::FManagedTypeRegistry::Get().BroadcastReload(1, Definitions);
            return true;
        }
    };

    inline Lumina::Scripting::FScriptExportField ScalarField(const char* Name, Lumina::EPropertyTypeFlags Kind)
    {
        Lumina::Scripting::FScriptExportField Field;
        Field.Name = Lumina::FName(Name);
        Field.Type = Lumina::MakeShared<Lumina::Scripting::FScriptExportType>();
        Field.Type->Kind = Kind;
        return Field;
    }

    // Mints a C# class the way a reload does, laid out and with its default object built.
    inline Lumina::CScriptClass* MintWith(const char* ClassName, const Lumina::Scripting::FScriptExportSchema& Schema,
        const char* NativeBase = "CScriptableTest")
    {
        using namespace Lumina;

        CScriptClass* Minted = FScriptableRegistry::Mint(ClassName, NativeBase);
        if (Minted == nullptr)
        {
            return nullptr;
        }
        Scripting::AppendScriptPropertiesToClass(Minted, Schema);
        RegisterPendingTypes();
        Minted->Link();
        Minted->GetDefaultObject();
        return Minted;
    }

    // An instance's size is fixed at allocation, so a new layout needs a new class and the reinstancer moves the live instances onto it.
    inline Lumina::CScriptClass* Reshape(Lumina::CScriptClass* Old, const char* NewName,
        const Lumina::Scripting::FScriptExportSchema& Schema, const char* NativeBase = "CScriptableTest")
    {
        using namespace Lumina;

        CScriptClass* New = MintWith(NewName, Schema, NativeBase);
        if (New == nullptr)
        {
            return nullptr;
        }

        FObjectReinstancer Reinstancer;
        Reinstancer.MapClass(Old, New);
        Reinstancer.Commit();
        return New;
    }

    // Publishes a C# enum the way a reload does, so a schema can name it, which retires any published earlier.
    inline void PublishEnum(const char* Name, Lumina::EPropertyTypeFlags Underlying,
        std::initializer_list<Lumina::Scripting::FScriptEnumEntry> Entries)
    {
        using namespace Lumina;

        Scripting::FManagedTypeDefinition Definition;
        Definition.Kind = Scripting::EManagedTypeKind::Enum;
        Definition.TypeName = FName(Name);
        Definition.EnumUnderlying = Underlying;
        Definition.EnumEntries.Reset();
        Definition.EnumEntries.Append(Entries.begin(), Entries.end());
        FScriptEnumRegistry::Get().Refresh(TSpan<const Scripting::FManagedTypeDefinition>(&Definition, 1));
    }

    inline Lumina::Scripting::FManagedTypeDefinition StructDefinition(const char* Name, Lumina::Scripting::FScriptExportSchema Schema)
    {
        Lumina::Scripting::FManagedTypeDefinition Definition;
        Definition.Kind = Lumina::Scripting::EManagedTypeKind::ScriptStruct;
        Definition.TypeName = Lumina::FName(Name);
        Definition.Schema = std::move(Schema);
        Definition.bHasSchema = true;
        return Definition;
    }

    // Publishes C# structs the way a reload does, which supersedes any published earlier and absent here.
    inline void PublishStructs(std::initializer_list<Lumina::Scripting::FManagedTypeDefinition> Definitions)
    {
        Lumina::FScriptStructRegistry::Get().Refresh(
            Lumina::TSpan<const Lumina::Scripting::FManagedTypeDefinition>(Definitions.begin(), Lumina::IntCastChecked<Lumina::int32>(Definitions.size())));
    }
}
