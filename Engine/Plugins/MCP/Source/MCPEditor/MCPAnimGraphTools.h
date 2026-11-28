#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPToolTypes.h"

#include "MCPAnimGraphTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SAnimGraphCanvasParams
    {
        GENERATED_BODY()

        // GUID or content path of the animation graph.
        PROPERTY()
        FString AnimGraph;

        // Node ids leading to the canvas: a State Machine id enters its states, a State id its blend tree. Empty is root.
        PROPERTY()
        TVector<int64> GraphPath;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphNodeTypeInfo
    {
        GENERATED_BODY()

        // Pass this to animgraph.node as NodeType.
        PROPERTY()
        FString Name;

        PROPERTY()
        FString DisplayName;

        PROPERTY()
        FString Category;

        PROPERTY()
        FString Description;
    };

    REFLECT()
    struct MCPEDITOR_API SListAnimGraphNodeTypesParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString AnimGraph;

        // Canvas whose node types to list; blend trees and state canvases take different ones.
        PROPERTY()
        TVector<int64> GraphPath;

        // Substring of the type name or category. Empty lists every type.
        PROPERTY()
        FString Contains;
    };

    REFLECT()
    struct MCPEDITOR_API SListAnimGraphNodeTypesResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SAnimGraphNodeTypeInfo> Types;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphNodeInfo
    {
        GENERATED_BODY()

        // Id for any tool taking a node, and for GraphPath to enter its canvas.
        PROPERTY()
        int64 Id = 0;

        PROPERTY()
        FString Type;

        // Title shown on the canvas, which carries a state or machine name.
        PROPERTY()
        FString Title;

        // True when the node owns a canvas; State Machine and State nodes create one on first write.
        PROPERTY()
        bool bHasCanvas = false;

        PROPERTY()
        float X = 0.0f;

        PROPERTY()
        float Y = 0.0f;

        PROPERTY()
        TVector<SGraphPinInfo> Pins;

        // Current values of this node's settable fields, as JSON.
        PROPERTY()
        FString Values;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphTransitionInfo
    {
        GENERATED_BODY()

        // A State, or the Any State node for an edge checked from every state.
        PROPERTY()
        int64 FromNode = 0;

        PROPERTY()
        int64 ToNode = 0;

        // Conditions, blend duration and priority, as JSON.
        PROPERTY()
        FString Values;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribeAnimGraphResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        // CAnimationGraphNodeGraph for a blend tree, CAnimStateMachineGraph for a state canvas.
        PROPERTY()
        FString CanvasClass;

        PROPERTY()
        TVector<SAnimGraphNodeInfo> Nodes;

        // State-to-state edges, present only on a state machine canvas.
        PROPERTY()
        TVector<SAnimGraphTransitionInfo> Transitions;
    };

    REFLECT()
    enum class EAnimGraphNodeAction : uint8
    {
        Add,
        Remove,
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphNodeParams
    {
        GENERATED_BODY()

        PROPERTY()
        EAnimGraphNodeAction Action = EAnimGraphNodeAction::Add;

        PROPERTY()
        FString AnimGraph;

        PROPERTY()
        TVector<int64> GraphPath;

        // Add only. Node type name, from animgraph.list_node_types.
        PROPERTY()
        FString NodeType;

        // Add only.
        PROPERTY()
        float X = 0.0f;

        // Add only.
        PROPERTY()
        float Y = 0.0f;

        // Remove only.
        PROPERTY()
        int64 Node = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphNodeResult
    {
        GENERATED_BODY()

        // Add only. Id of the new node.
        PROPERTY()
        int64 Id = 0;

        PROPERTY()
        TVector<SGraphPinInfo> Pins;
    };

    REFLECT()
    enum class EAnimGraphLinkAction : uint8
    {
        Connect,
        Disconnect,
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphLinkParams
    {
        GENERATED_BODY()

        PROPERTY()
        EAnimGraphLinkAction Action = EAnimGraphLinkAction::Connect;

        PROPERTY()
        FString AnimGraph;

        PROPERTY()
        TVector<int64> GraphPath;

        // Connect only. Node the value comes from; on a state canvas, the state a transition leaves.
        PROPERTY()
        int64 FromNode = 0;

        // Connect only. Output pin name on FromNode, as animgraph.describe reports it.
        PROPERTY()
        FString FromPin;

        // Connect only.
        PROPERTY()
        int64 ToNode = 0;

        // Connect only. Input pin name on ToNode.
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
    struct MCPEDITOR_API SSetAnimGraphNodePropertyParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString AnimGraph;

        PROPERTY()
        TVector<int64> GraphPath;

        PROPERTY()
        int64 Node = 0;

        // Field path on the node, such as StateName, Animation or PinDefaults.
        PROPERTY()
        FString Path;

        // New value as JSON: a number, a quoted string or an object.
        PROPERTY(RawJson)
        FString Value;
    };

    REFLECT()
    struct MCPEDITOR_API SSetAnimGraphTransitionPropertyParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString AnimGraph;

        // Path to the state machine canvas holding the transition.
        PROPERTY()
        TVector<int64> GraphPath;

        PROPERTY()
        int64 FromNode = 0;

        PROPERTY()
        int64 ToNode = 0;

        // Field path on the transition, such as Conditions, BlendDuration or Priority.
        PROPERTY()
        FString Path;

        PROPERTY(RawJson)
        FString Value;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphPropertyResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Previous;

        PROPERTY()
        FString Current;
    };

    REFLECT()
    struct MCPEDITOR_API SCompileAnimGraphParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString AnimGraph;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphCompileResult
    {
        GENERATED_BODY()

        PROPERTY()
        bool bSucceeded = false;

        // Each as "[Name] Description (node Id)". Node ids are local to the canvas that raised them.
        PROPERTY()
        TVector<FString> Errors;

        PROPERTY()
        TVector<FString> Warnings;

        // Whether distant characters may run this graph on the GPU crowd tier, the graph's GPU Crowd setting.
        PROPERTY()
        bool bGpuCrowd = false;

        // Nodes distant crowd characters skip, each as "Title (why)".
        PROPERTY()
        TVector<FString> CrowdSkipped;

        // Clips that keep a distant character on the CPU while they play.
        PROPERTY()
        TVector<FString> CrowdCpuClips;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphInstanceParams
    {
        GENERATED_BODY()

        // An entity in the scene on show, the playing world during Play.
        PROPERTY()
        FString Entity;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphInstanceInput
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        FString Component;

        // False when no component type of that name exists right now, such as after a script removed it.
        PROPERTY()
        bool bTypeFound = false;

        // Whether the entity, or an ancestor when the input climbs, has the component this frame.
        PROPERTY()
        bool bOnEntity = false;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphInstanceValue
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        float Value = 0.0f;

        // An object parameter's asset name, empty for a value or a null asset.
        PROPERTY()
        FString Object;

        // False when the path no longer resolves, so the graph reads its default.
        PROPERTY()
        bool bResolved = false;
    };

    REFLECT()
    struct MCPEDITOR_API SAnimGraphInstanceResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString AnimGraph;

        PROPERTY()
        TVector<SAnimGraphInstanceInput> Inputs;

        // What the graph read last update, in parameter order, objects after values.
        PROPERTY()
        TVector<SAnimGraphInstanceValue> Parameters;
    };

    // Animation graph assets, their canvases, nodes, links and compiled instances.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CAnimGraphToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // List the node types one animation graph canvas accepts; blend trees and state canvases differ.
        FUNCTION(ReadOnly)
        static FString ListNodeTypes(const SListAnimGraphNodeTypesParams& Params, SListAnimGraphNodeTypesResult& Result);

        // Report one animation graph canvas, with every node's pins, links and field values, and on a state machine canvas every transition.
        FUNCTION(ReadOnly)
        static FString Describe(const SAnimGraphCanvasParams& Params, SDescribeAnimGraphResult& Result);

        // Add or remove a node on one animation graph canvas. Add returns the node's id and pins; X grows right and Y down. Remove takes its links, transitions and any canvas it owns.
        FUNCTION()
        static FString Node(const SAnimGraphNodeParams& Params, SAnimGraphNodeResult& Result);

        // Connect wires an output pin into an input pin; between two states it creates a transition. Disconnect clears every link on Node.Pin, deleting any transitions it carried.
        FUNCTION()
        static FString Link(const SAnimGraphLinkParams& Params);

        // Set one field on one node, such as a clip or a state's name. An unwired value pin's default lives in PinDefaults, a list of PinName and Value pairs.
        FUNCTION()
        static FString SetNodeProperty(const SSetAnimGraphNodePropertyParams& Params, SAnimGraphPropertyResult& Result);

        // Set one field on the transition between two states. Conditions takes a list of {ConditionSource, ParameterName, CurveName, Compare, CompareValue}.
        FUNCTION()
        static FString SetTransitionProperty(const SSetAnimGraphTransitionPropertyParams& Params, SAnimGraphPropertyResult& Result);

        // Compile an animation graph into the bytecode its entities run and report its errors. Save with assets.save afterwards.
        FUNCTION()
        static FString Compile(const SCompileAnimGraphParams& Params, SAnimGraphCompileResult& Result);

        // Report what the animation graph on one entity read last update, with each input, whether its component is found, and every parameter value.
        FUNCTION(ReadOnly)
        static FString Instance(const SAnimGraphInstanceParams& Params, SAnimGraphInstanceResult& Result);
    };
}
