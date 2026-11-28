#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"

#include "MCPToolsetTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SToolsetInfo
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        // Empty for a toolset that is only a shared name prefix.
        PROPERTY()
        FString Description;

        // Short names, so the full one to call is the toolset name, a dot and this.
        PROPERTY()
        TVector<FString> Tools;
    };

    REFLECT()
    struct MCPEDITOR_API SListToolsetsResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SToolsetInfo> Toolsets;
    };

    REFLECT()
    struct MCPEDITOR_API SToolDescription
    {
        GENERATED_BODY()

        // The full name call_tool takes.
        PROPERTY()
        FString Name;

        PROPERTY()
        FString Description;

        PROPERTY()
        bool bReadOnly = false;

        // JSON schema of the Arguments object call_tool passes on.
        PROPERTY(RawJson)
        FString Arguments;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribeToolsetResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SToolDescription> Tools;
    };

    REFLECT()
    struct MCPEDITOR_API SCallToolParams
    {
        GENERATED_BODY()

        // Full tool name, such as scene.find.
        PROPERTY()
        FString Tool;

        // The tool's arguments as one object, shaped by its schema from describe_toolset.
        PROPERTY(RawJson)
        FString Arguments;
    };

    namespace MCP
    {
        inline constexpr FStringView GCallToolName = "call_tool";

        // The part of a tool name before its first dot, empty for a tool tools/list advertises directly.
        NODISCARD MCPEDITOR_API FStringView GetToolsetName(FStringView ToolName);
    }

    // Discovery for the tools call_tool runs, which tools/list leaves out.
    REFLECT(NoCSharp, TopLevel)
    class MCPEDITOR_API CDiscoveryToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // List every toolset and the tools in it. Read one toolset's argument schemas with describe_toolset, then run a tool with call_tool.
        FUNCTION(ReadOnly, AnyThread)
        static FString ListToolsets(SListToolsetsResult& Result);

        // Each tool in Toolset (a name from list_toolsets, such as scene) with its description and the JSON schema of its arguments. Tools narrows it to the ones you need, by short or full name.
        FUNCTION(ReadOnly, AnyThread)
        static FString DescribeToolset(const FString& Toolset, const TVector<FString>& Tools, SDescribeToolsetResult& Result);
    };
}
