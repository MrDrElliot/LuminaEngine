#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPToolTypes.h"

#include "MCPGraphTools.generated.h"

namespace Lumina
{
    class CEdGraphNode;
    class CEdNodeGraph;

    REFLECT()
    struct MCPEDITOR_API SGraphCanvasParams
    {
        GENERATED_BODY()

        // Graph editor tab id from editor.tabs, or a unique part of its name. Open the asset with editor.open first.
        PROPERTY()
        FString Tab;

        // Node ids leading into a nested canvas, such as a state machine's states. Empty is the canvas the tab shows.
        PROPERTY()
        TVector<int64> GraphPath;
    };

    REFLECT()
    struct MCPEDITOR_API SGraphNodeTypeInfo
    {
        GENERATED_BODY()

        // Pass this to graph.node as NodeType.
        PROPERTY()
        FString Name;

        PROPERTY()
        FString DisplayName;

        PROPERTY()
        FString Category;

        PROPERTY()
        FString Description;

        // Names graph.node takes as Variant, for a type that places as several different nodes.
        PROPERTY()
        TVector<FString> Variants;

        // JSON Schema of the fields graph.set_node_property can set.
        PROPERTY()
        FString ParameterSchema;
    };

    REFLECT()
    struct MCPEDITOR_API SListGraphNodeTypesParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString Tab;

        // Canvas whose node types to list, since a nested canvas can take different ones.
        PROPERTY()
        TVector<int64> GraphPath;

        // Substring of the type name or category. Empty lists every type.
        PROPERTY()
        FString Contains;

        // Include each type's ParameterSchema, which is large.
        PROPERTY()
        bool bIncludeSchema = false;
    };

    REFLECT()
    struct MCPEDITOR_API SListGraphNodeTypesResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SGraphNodeTypeInfo> Types;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribeGraphResult
    {
        GENERATED_BODY()

        // Class of the canvas, which decides the node types it takes.
        PROPERTY()
        FString GraphClass;

        PROPERTY()
        TVector<SGraphNodeInfo> Nodes;
    };

    REFLECT()
    enum class EGraphNodeAction : uint8
    {
        Add,
        Remove,
        Move,
    };

    REFLECT()
    struct MCPEDITOR_API SGraphNodeParams
    {
        GENERATED_BODY()

        PROPERTY()
        EGraphNodeAction Action = EGraphNodeAction::Add;

        PROPERTY()
        FString Tab;

        PROPERTY()
        TVector<int64> GraphPath;

        // Add only. Node type name, from graph.list_node_types.
        PROPERTY()
        FString NodeType;

        // Add only. One of the type's Variants, or empty.
        PROPERTY()
        FString Variant;

        // Add and Move.
        PROPERTY()
        float X = 0.0f;

        // Add and Move.
        PROPERTY()
        float Y = 0.0f;

        // Remove and Move.
        PROPERTY()
        int64 Node = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SGraphNodeResult
    {
        GENERATED_BODY()

        // Add only. Id of the new node.
        PROPERTY()
        int64 Id = 0;

        PROPERTY()
        TVector<SGraphPinInfo> Pins;
    };

    REFLECT()
    enum class EGraphLinkAction : uint8
    {
        Connect,
        Disconnect,
    };

    REFLECT()
    struct MCPEDITOR_API SGraphLinkParams
    {
        GENERATED_BODY()

        PROPERTY()
        EGraphLinkAction Action = EGraphLinkAction::Connect;

        PROPERTY()
        FString Tab;

        PROPERTY()
        TVector<int64> GraphPath;

        // Connect only. Node the value comes from.
        PROPERTY()
        int64 FromNode = 0;

        // Connect only. Output pin name on FromNode, as graph.describe reports it.
        PROPERTY()
        FString FromPin;

        // Connect only.
        PROPERTY()
        int64 ToNode = 0;

        // Connect only. Input pin on ToNode.
        PROPERTY()
        FString ToPin;

        // Disconnect only.
        PROPERTY()
        int64 Node = 0;

        // Disconnect only. Pin whose links are cleared, in either direction.
        PROPERTY()
        FString Pin;
    };

    REFLECT()
    struct MCPEDITOR_API SSetGraphNodePropertyParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString Tab;

        PROPERTY()
        TVector<int64> GraphPath;

        PROPERTY()
        int64 Node = 0;

        // Field path on the node, such as Value or Value.X.
        PROPERTY()
        FString Path;

        // New value as JSON, meaning a number, a quoted string or an object.
        PROPERTY(RawJson)
        FString Value;
    };

    REFLECT()
    struct MCPEDITOR_API SGraphPropertyResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Previous;

        PROPERTY()
        FString Current;
    };

    REFLECT()
    struct MCPEDITOR_API SCompileGraphResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bSucceeded = false;

        // What the tab's compiler said. graph.describe then lists each node's errors and warnings.
        PROPERTY()
        FString Log;
    };

    // Any node graph an open editor tab shows, an audio graph or a plugin's own included, through one set of node, link and compile tools.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CGraphToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // List every node type the canvas takes.
        FUNCTION(ReadOnly)
        static FString ListNodeTypes(const SListGraphNodeTypesParams& Params, SListGraphNodeTypesResult& Result);

        // Report the canvas, meaning every node, its pins with their types, what they connect to and its errors.
        FUNCTION(ReadOnly)
        static FString Describe(const SGraphCanvasParams& Params, SDescribeGraphResult& Result);

        // Add, remove or move a node. Add returns the node's id and pins; X grows right and Y down, so place a node left of the node it feeds.
        FUNCTION()
        static FString Node(const SGraphNodeParams& Params, SGraphNodeResult& Result);

        // Connect wires FromNode.FromPin (an output) into ToNode.ToPin (an input), refusing with the graph's reason when the types do not fit. Disconnect clears every link on Node.Pin.
        FUNCTION()
        static FString Link(const SGraphLinkParams& Params);

        // Set one field on one node.
        FUNCTION()
        static FString SetNodeProperty(const SSetGraphNodePropertyParams& Params, SGraphPropertyResult& Result);

        // Run the tab's compile and report what it said. Save with assets.save afterwards.
        FUNCTION()
        static FString Compile(const SGraphCanvasParams& Params, SCompileGraphResult& Result);
    };

    namespace MCP
    {
        MCPEDITOR_API void CollectPins(CEdGraphNode* Node, TVector<SGraphPinInfo>& Out);
        MCPEDITOR_API void DescribeNode(CEdGraphNode* Node, SGraphNodeInfo& Out);
        bool RemoveGraphNode(CEdNodeGraph* Graph, int64 NodeId, FString& OutError);
        bool ConnectGraphPins(CEdNodeGraph* Graph, int64 FromNode, const FString& FromPin, int64 ToNode, const FString& ToPin, FString& OutError);
        bool DisconnectGraphPin(CEdNodeGraph* Graph, int64 NodeId, const FString& PinName, FString& OutError);
    }
}
