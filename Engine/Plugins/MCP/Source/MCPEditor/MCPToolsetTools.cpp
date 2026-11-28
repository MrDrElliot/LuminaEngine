#include "MCPToolsetTools.h"

#include "Agent/AgentToolCall.h"
#include "Agent/AgentToolRegistry.h"
#include "Containers/Algorithm.h"

namespace Lumina::MCP
{
    namespace MCPToolsetToolsInternal
    {
        FStringView GetShortToolName(FStringView ToolName)
        {
            const int32 Dot = ToolName.Find('.');
            return Dot == Constants::kIndexNone ? ToolName : ToolName.RightChop(Dot + 1);
        }

        bool WantsTool(const TVector<FString>& Wanted, FStringView ToolName)
        {
            return Wanted.IsEmpty() || Algo::AnyOf(Wanted, [ToolName](const FString& Name)
            {
                return FStringView(Name) == ToolName || FStringView(Name) == GetShortToolName(ToolName);
            });
        }
    }

    using namespace MCPToolsetToolsInternal;

    FStringView GetToolsetName(FStringView ToolName)
    {
        const int32 Dot = ToolName.Find('.');
        return Dot == Constants::kIndexNone ? FStringView() : ToolName.Left(Dot);
    }
}

namespace Lumina
{
    FString CDiscoveryToolset::ListToolsets(SListToolsetsResult& Result)
    {
        using namespace MCP;
        using namespace MCP::MCPToolsetToolsInternal;
        Agent::FToolRegistry::Get().ForEachTool([&Result](const Agent::FTool& Tool)
        {
            const FStringView Toolset = GetToolsetName(Tool.Name);
            if (Toolset.IsEmpty())
            {
                return;
            }

            const auto Found = Algo::FindIf(Result.Toolsets, [Toolset](const SToolsetInfo& Existing) { return FStringView(Existing.Name) == Toolset; });
            SToolsetInfo& Info = Found != Result.Toolsets.end() ? *Found : Result.Toolsets.EmplaceGetRef();
            Info.Name = Toolset;
            Info.Tools.Add(GetShortToolName(Tool.Name));
        });

        Algo::Sort(Result.Toolsets, [](const SToolsetInfo& A, const SToolsetInfo& B) { return A.Name < B.Name; });
        for (SToolsetInfo& Info : Result.Toolsets)
        {
            Algo::Sort(Info.Tools);
            Info.Description = Agent::FToolRegistry::Get().GetToolsetDescription(FStringView(Info.Name));
        }
        return {};
    }

    FString CDiscoveryToolset::DescribeToolset(const FString& Toolset, const TVector<FString>& Tools, SDescribeToolsetResult& Result)
    {
        using namespace MCP;
        using namespace MCP::MCPToolsetToolsInternal;
        Agent::FToolRegistry::Get().ForEachTool([&](const Agent::FTool& Tool)
        {
            if (GetToolsetName(Tool.Name) != FStringView(Toolset) || !WantsTool(Tools, Tool.Name))
            {
                return;
            }

            const Agent::FSchemaResult Schema = Agent::GenerateArgumentsSchema(Tool);
            if (!Schema.IsValid())
            {
                return;
            }

            SToolDescription& Description = Result.Tools.EmplaceGetRef();
            Description.Name        = Tool.Name;
            Description.Description = Tool.Description;
            Description.bReadOnly   = Tool.Effect == Agent::EToolEffect::ReadOnly;
            Description.Arguments   = Schema.Schema.ToString();
        });

        if (Result.Tools.IsEmpty())
        {
            return Lumina::Format("No tools match in toolset '{}'. list_toolsets names them.", Toolset);
        }

        Algo::Sort(Result.Tools, [](const SToolDescription& A, const SToolDescription& B) { return A.Name < B.Name; });
        return {};
    }
}
