#include "AgentCorePCH.h"
#include "Agent/AgentToolRegistry.h"

#include "Agent/AgentToolCall.h"
#include "Agent/AgentToolSchema.h"
#include "Agent/AgentToolset.h"
#include "Containers/StringFormat.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Threading/Thread.h"
#include "Log/Log.h"

namespace Lumina::Agent
{
    namespace AgentToolRegistryInternal
    {
        bool IsUpperAscii(char C) { return C >= 'A' && C <= 'Z'; }
        bool IsLowerOrDigit(char C) { return (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9'); }
        char ToLowerAscii(char C) { return IsUpperAscii(C) ? static_cast<char>(C - 'A' + 'a') : C; }

        // GpuProfile becomes gpu_profile and GPUTime becomes gpu_time, matching the hand-registered tool names.
        FString ToSnakeCase(FStringView Name)
        {
            FString Out;
            for (int32 Index = 0; Index < Name.Len(); ++Index)
            {
                const char C = Name[Index];
                const bool bAfterLower = Index > 0 && IsLowerOrDigit(Name[Index - 1]);
                const bool bEndsAcronym = Index > 0 && IsUpperAscii(Name[Index - 1]) && Index + 1 < Name.Len() && IsLowerOrDigit(Name[Index + 1]);
                if (IsUpperAscii(C) && (bAfterLower || bEndsAcronym))
                {
                    Out += '_';
                }
                Out += ToLowerAscii(C);
            }
            return Out;
        }

        // CAnimGraphToolset becomes animgraph, one lowercase word like the hand-registered prefixes.
        FString ToolsetNameOf(const CClass& Toolset)
        {
            const FString FullName = Toolset.GetName().ToString();
            FStringView Name(FullName);
            if (Name.Len() > 1 && Name[0] == 'C' && IsUpperAscii(Name[1]))
            {
                Name = Name.RightChop(1);
            }

            constexpr FStringView Suffix = "Toolset";
            if (Name.Len() > Suffix.Len() && Name.EndsWith(Suffix))
            {
                Name = Name.LeftChop(Suffix.Len());
            }

            FString Out;
            for (const char C : Name)
            {
                Out += ToLowerAscii(C);
            }
            return Out;
        }

        // The struct a lone argument or a lone output stands for, so its fields are the arguments or the result.
        CStruct* FindLoneStruct(const FFunction& Function, bool bOutput)
        {
            FProperty* Found = nullptr;
            for (FProperty* Property : Function.GetArguments())
            {
                if (Property->IsOutParam() != bOutput)
                {
                    continue;
                }
                if (Found != nullptr)
                {
                    return nullptr;
                }
                Found = Property;
            }
            return Found != nullptr && Found->GetType() == EPropertyTypeFlags::Struct ? static_cast<FStructProperty*>(Found)->GetStruct() : nullptr;
        }
    }

    using namespace AgentToolRegistryInternal;

    FToolRegistry& FToolRegistry::Get()
    {
        static FToolRegistry Registry;
        return Registry;
    }

    bool FToolRegistry::RegisterInternal(FStringView Owner, FStringView Name, FStringView Description, FTool&& Tool)
    {
        if (Name.IsEmpty())
        {
            LOG_WARN("[AgentTools] Refused a tool with no name.");
            return false;
        }

        // Refused here rather than at call time, so a tool can never advertise a shape nothing can parse.
        if (const FSchemaResult Schema = GenerateArgumentsSchema(Tool); !Schema.IsValid())
        {
            LOG_WARN("[AgentTools] Refused '{}' because its parameters cannot be described. {}",
                Name, Schema.Error);
            return false;
        }

        if (Tool.ResultType != nullptr)
        {
            if (const FSchemaResult Schema = GenerateSchema(Tool.ResultType); !Schema.IsValid())
            {
                LOG_WARN("[AgentTools] Refused '{}' because its result cannot be described. {}",
                    Name, Schema.Error);
                return false;
            }
        }

        Tool.Owner       = FString(Owner.GetData(), Owner.Len());
        Tool.Name        = FString(Name.GetData(), Name.Len());
        Tool.Description = FString(Description.GetData(), Description.Len());

        const FString Key = Tool.Name;

        FWriteScopeLock Lock(ToolsMutex);

        // A silent replacement would leave two owners believing they own the name.
        if (!Tools.TryAdd(Key, Move(Tool)))
        {
            LOG_WARN("[AgentTools] '{}' is already registered and was not replaced.", Name);
            return false;
        }
        return true;
    }

    int32 FToolRegistry::RegisterToolset(FStringView Owner, CClass* Toolset)
    {
        if (Toolset == nullptr)
        {
            return 0;
        }

        const FString ToolsetName = ToolsetNameOf(*Toolset);

        // A server's own tools, such as list_toolsets, sit beside call_tool rather than inside a toolset.
        const bool bTopLevel = Toolset->HasMeta("TopLevel");

        int32 Registered = 0;
        for (const FFunction* Function : Toolset->GetFunctions())
        {
            const FString Short = ToSnakeCase(Function->GetFunctionName().ToString());
            const FString Name  = bTopLevel ? Short : Lumina::Format("{}.{}", ToolsetName, Short);

            const FProperty* Return = Function->GetReturnParam();
            if (!Function->IsStatic() || Return == nullptr || Return->GetType() != EPropertyTypeFlags::String)
            {
                LOG_WARN("[AgentTools] Refused '{}' because a toolset function has to be static and return its failure as an FString.", Name);
                continue;
            }

            FTool Tool;
            Tool.Function   = Function;
            Tool.ParamsType = FindLoneStruct(*Function, false);
            Tool.ResultType = FindLoneStruct(*Function, true);
            Tool.Effect     = Function->HasMetadata("ReadOnly") ? EToolEffect::ReadOnly : EToolEffect::Mutating;
            Tool.Thread     = Function->HasMetadata("AnyThread") ? EToolThread::Any : EToolThread::GameThread;

            Registered += RegisterInternal(Owner, FStringView(Name), Function->GetMetadata("ToolTip").View(), Move(Tool)) ? 1 : 0;
        }

        FToolsetEntry Entry;
        Entry.Owner       = FString(Owner.GetData(), Owner.Len());
        Entry.Description = Toolset->HasMeta("ToolTip") ? Toolset->GetMeta("ToolTip") : FString();

        FWriteScopeLock Lock(ToolsMutex);
        Toolsets.Add(ToolsetName, Move(Entry));
        return Registered;
    }

    int32 FToolRegistry::RegisterAllToolsets(FStringView Owner)
    {
        TVector<CClass*> Found;
        {
            FReadScopeLock Lock(ToolsMutex);
            for (TObjectIterator<CClass> It; It; ++It)
            {
                // Already registered, so calling this again after more modules load adds only their toolsets.
                if (*It != CAgentToolset::StaticClass() && (*It)->IsChildOf(CAgentToolset::StaticClass()) && !Toolsets.Contains(ToolsetNameOf(**It)))
                {
                    Found.Add(*It);
                }
            }
        }

        int32 Registered = 0;
        for (CClass* Toolset : Found)
        {
            Registered += RegisterToolset(Owner, Toolset);
        }
        return Registered;
    }

    FString FToolRegistry::GetToolsetDescription(FStringView Toolset) const
    {
        const FString Key(Toolset.GetData(), Toolset.Len());

        FReadScopeLock Lock(ToolsMutex);
        const auto Found = Toolsets.Find(Key);
        return Found != nullptr ? Found->Description : FString();
    }

    bool FToolRegistry::Unregister(FStringView Name)
    {
        const FString Key(Name.GetData(), Name.Len());

        FWriteScopeLock Lock(ToolsMutex);
        return Tools.Remove(Key) > 0;
    }

    int32 FToolRegistry::UnregisterOwner(FStringView Owner)
    {
        const FString Match(Owner.GetData(), Owner.Len());

        FWriteScopeLock Lock(ToolsMutex);

        for (auto It = Toolsets.begin(); It != Toolsets.end(); )
        {
            It = It->Value.Owner == Match ? Toolsets.Remove(It) : ++It;
        }

        int32 Removed = 0;
        for (auto It = Tools.begin(); It != Tools.end(); )
        {
            if (It->Value.Owner == Match)
            {
                It = Tools.Remove(It);
                ++Removed;
            }
            else
            {
                ++It;
            }
        }

        return Removed;
    }

    bool FToolRegistry::Contains(FStringView Name) const
    {
        const FString Key(Name.GetData(), Name.Len());

        FReadScopeLock Lock(ToolsMutex);
        return Tools.Contains(Key);
    }

    int32 FToolRegistry::GetToolCount() const
    {
        FReadScopeLock Lock(ToolsMutex);
        return Tools.Num();
    }

    bool FToolRegistry::TryGetTool(FStringView Name, FTool& OutTool) const
    {
        const FString Key(Name.GetData(), Name.Len());

        FReadScopeLock Lock(ToolsMutex);

        const auto Found = Tools.Find(Key);
        if (Found == nullptr)
        {
            return false;
        }

        OutTool = (*Found);
        return true;
    }

    void FToolRegistry::ForEachTool(const TFunction<void(const FTool&)>& Functor) const
    {
        if (!Functor)
        {
            return;
        }

        FReadScopeLock Lock(ToolsMutex);
        for (const auto& [Name, Tool] : Tools)
        {
            Functor(Tool);
        }
    }
}
