#include "MCPGraphTools.h"

#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolSchema.h"
#include "MCPServer.h"
#include "MCPTextMatch.h"
#include "Session/SessionOps.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "UI/Tools/NodeGraph/NodeGraphOps.h"

namespace Lumina::MCP
{
    void CollectPins(CEdGraphNode* Node, TVector<SGraphPinInfo>& Out)
    {
        const auto Append = [&](const TVector<TStrongObjectPtr<CEdNodeGraphPin>>& Pins, const char* Direction)
        {
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : Pins)
            {
                if (!Pin.IsValid())
                {
                    continue;
                }

                SGraphPinInfo Info;
                Info.Name      = Pin->GetPinName();
                Info.Direction = Direction;
                Info.Type      = Pin->GetPinTypeName();
                if (Info.Type.IsEmpty() && Pin->IsExecutionPin())
                {
                    Info.Type = "Execution";
                }

                for (CEdNodeGraphPin* Other : Pin->GetConnections())
                {
                    if (Other != nullptr && Other->GetOwningNode() != nullptr)
                    {
                        Info.Connections.Add({ Other->GetOwningNode()->GetNodeID(), Other->GetPinName() });
                    }
                }

                Out.Add(Move(Info));
            }
        };

        Append(Node->GetInputPins(), "Input");
        Append(Node->GetOutputPins(), "Output");
    }

    void DescribeNode(CEdGraphNode* Node, SGraphNodeInfo& Out)
    {
        Out.Id          = Node->GetNodeID();
        Out.Type        = Node->GetClass()->GetName().ToString();
        Out.DisplayName = FString(Node->GetNodeDisplayName());
        Out.X           = Node->GetNodeX();
        Out.Y           = Node->GetNodeY();

        CollectPins(Node, Out.Pins);

        FJsonValue Values;
        if (Agent::WriteStruct(Node->GetClass(), Node, Values).IsValid())
        {
            Out.Values = Values.ToString();
        }

        for (const EdNodeGraph::FError& Error : Node->GetErrors())
        {
            Out.Errors.Add(Lumina::Format("{} {}", Error.Name, Error.Description));
        }
        for (const EdNodeGraph::FError& Warning : Node->GetWarnings())
        {
            Out.Warnings.Add(Lumina::Format("{} {}", Warning.Name, Warning.Description));
        }
    }

    bool RemoveGraphNode(CEdNodeGraph* Graph, int64 NodeId, FString& OutError)
    {
        CEdGraphNode* Node = NodeGraphOps::FindNode(Graph, NodeId);
        if (Node == nullptr)
        {
            OutError = Lumina::Format("No node {} is in this graph.", NodeId);
            return false;
        }

        return NodeGraphOps::RemoveNode(Graph, Node, OutError);
    }

    bool ConnectGraphPins(CEdNodeGraph* Graph, int64 FromNode, const FString& FromPin, int64 ToNode, const FString& ToPin, FString& OutError)
    {
        CEdGraphNode* From = NodeGraphOps::FindNode(Graph, FromNode);
        CEdGraphNode* To   = NodeGraphOps::FindNode(Graph, ToNode);

        if (From == nullptr || To == nullptr)
        {
            OutError = Lumina::Format("No node {} is in this graph.", From == nullptr ? FromNode : ToNode);
            return false;
        }

        CEdNodeGraphPin* OutputPin = NodeGraphOps::FindPin(From, FStringView(FromPin), ENodePinDirection::Output);
        if (OutputPin == nullptr)
        {
            OutError = Lumina::Format("Node {} has no output pin '{}'. It has {}.",
                FromNode, FromPin, NodeGraphOps::DescribePinNames(From, ENodePinDirection::Output));
            return false;
        }

        CEdNodeGraphPin* InputPin = NodeGraphOps::FindPin(To, FStringView(ToPin), ENodePinDirection::Input);
        if (InputPin == nullptr)
        {
            OutError = Lumina::Format("Node {} has no input pin '{}'. It has {}.",
                ToNode, ToPin, NodeGraphOps::DescribePinNames(To, ENodePinDirection::Input));
            return false;
        }

        return NodeGraphOps::ConnectPins(Graph, OutputPin, InputPin, OutError);
    }

    bool DisconnectGraphPin(CEdNodeGraph* Graph, int64 NodeId, const FString& PinName, FString& OutError)
    {
        CEdGraphNode* Node = NodeGraphOps::FindNode(Graph, NodeId);
        if (Node == nullptr)
        {
            OutError = Lumina::Format("No node {} is in this graph.", NodeId);
            return false;
        }

        CEdNodeGraphPin* Pin = NodeGraphOps::FindPin(Node, FStringView(PinName), ENodePinDirection::Input);
        if (Pin == nullptr)
        {
            Pin = NodeGraphOps::FindPin(Node, FStringView(PinName), ENodePinDirection::Output);
        }

        if (Pin == nullptr)
        {
            OutError = Lumina::Format("Node {} has no pin '{}'.", NodeId, PinName);
            return false;
        }

        return NodeGraphOps::DisconnectPin(Graph, Pin, OutError);
    }
}

namespace Lumina
{
    FString CGraphToolset::ListNodeTypes(const SListGraphNodeTypesParams& In, SListGraphNodeTypesResult& Out)
    {
        FString Error;
        CEdNodeGraph* Graph = SessionOps::FindTabNodeGraph(FStringView(In.Tab), In.GraphPath, Error);
        if (Graph == nullptr)
        {
            return Error;
        }

        for (CClass* Class : NodeGraphOps::GetPlaceableNodeTypes(Graph->GetClass()))
        {
            CEdGraphNode* CDO = Class->GetDefaultObject<CEdGraphNode>();
            if (CDO == nullptr)
            {
                continue;
            }

            SGraphNodeTypeInfo Info;
            Info.Name        = Class->GetName().ToString();
            Info.DisplayName = FString(CDO->GetNodeDisplayName());
            Info.Category    = FString(*CDO->GetNodeCategory());
            Info.Description = FString(CDO->GetNodeTooltip());

            if (!MCP::ContainsText(FStringView(Info.Name), In.Contains)
                && !MCP::ContainsText(FStringView(Info.Category), In.Contains))
            {
                continue;
            }

            TVector<FGraphNodeVariant> Variants;
            CDO->GetVariants(Variants);
            for (const FGraphNodeVariant& Variant : Variants)
            {
                Info.Variants.Add(Variant.Name.ToString());
            }

            if (In.bIncludeSchema)
            {
                const Agent::FSchemaResult Schema = Agent::GenerateSchema(Class);
                if (Schema.IsValid())
                {
                    Info.ParameterSchema = Schema.Schema.ToString();
                }
            }

            Out.Types.Add(Move(Info));
        }

        return {};
    }

    FString CGraphToolset::Describe(const SGraphCanvasParams& In, SDescribeGraphResult& Out)
    {
        FString Error;
        CEdNodeGraph* Graph = SessionOps::FindTabNodeGraph(FStringView(In.Tab), In.GraphPath, Error);
        if (Graph == nullptr)
        {
            return Error;
        }

        Out.GraphClass = Graph->GetClass()->GetName().ToString();
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Graph->Nodes)
        {
            if (Node.IsValid())
            {
                MCP::DescribeNode(Node.Get(), Out.Nodes.EmplaceGetRef());
            }
        }

        return {};
    }

    FString CGraphToolset::Node(const SGraphNodeParams& In, SGraphNodeResult& Out)
    {
        FString Error;
        CEdNodeGraph* Graph = SessionOps::FindTabNodeGraph(FStringView(In.Tab), In.GraphPath, Error);
        if (Graph == nullptr)
        {
            return Error;
        }

        if (In.Action == EGraphNodeAction::Add)
        {
            CClass* NodeClass = NodeGraphOps::ResolveNodeType(Graph->GetClass(), FStringView(In.NodeType));
            if (NodeClass == nullptr)
            {
                return Lumina::Format("This graph takes no node type named '{}'. Use graph.list_node_types.", In.NodeType);
            }

            CEdGraphNode* Node = NodeGraphOps::AddNode(Graph, NodeClass, In.X, In.Y, FName(In.Variant));
            if (Node == nullptr)
            {
                return "The graph refused to create that node.";
            }

            Out.Id = Node->GetNodeID();
            MCP::CollectPins(Node, Out.Pins);
        }
        else if (In.Action == EGraphNodeAction::Remove)
        {
            if (!MCP::RemoveGraphNode(Graph, In.Node, Error))
            {
                return Error;
            }
        }
        else if (!NodeGraphOps::MoveNode(Graph, NodeGraphOps::FindNode(Graph, In.Node), In.X, In.Y))
        {
            return Lumina::Format("No node {} is in this graph.", In.Node);
        }

        MCP::MarkAssetDirty(Graph);
        return {};
    }

    FString CGraphToolset::Link(const SGraphLinkParams& In)
    {
        FString Error;
        CEdNodeGraph* Graph = SessionOps::FindTabNodeGraph(FStringView(In.Tab), In.GraphPath, Error);
        if (Graph == nullptr)
        {
            return Error;
        }

        const bool bDone = In.Action == EGraphLinkAction::Connect
            ? MCP::ConnectGraphPins(Graph, In.FromNode, In.FromPin, In.ToNode, In.ToPin, Error)
            : MCP::DisconnectGraphPin(Graph, In.Node, In.Pin, Error);
        if (!bDone)
        {
            return Error;
        }

        MCP::MarkAssetDirty(Graph);
        return {};
    }

    FString CGraphToolset::SetNodeProperty(const SSetGraphNodePropertyParams& In, SGraphPropertyResult& Out)
    {
        FString Error;
        CEdNodeGraph* Graph = SessionOps::FindTabNodeGraph(FStringView(In.Tab), In.GraphPath, Error);
        if (Graph == nullptr)
        {
            return Error;
        }

        CEdGraphNode* Node = NodeGraphOps::FindNode(Graph, In.Node);
        if (Node == nullptr)
        {
            return Lumina::Format("No node {} is in this graph.", In.Node);
        }

        FJsonValue Value;
        if (!FJsonValue::Parse(In.Value, Value))
        {
            return "Value is not JSON. Strings need quotes, so a quoted name rather than a bare word.";
        }

        const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
            Node->GetClass(), Node, Node, FStringView(In.Path), Value, "Set Graph Node Property (agent)");
        if (!Edit.IsValid())
        {
            return Edit.Error;
        }

        NodeGraphOps::NotifyNodeValuesChanged(Graph);
        Out.Previous = Edit.Previous;
        Out.Current  = Edit.Current;

        MCP::MarkAssetDirty(Graph);
        return {};
    }

    FString CGraphToolset::Compile(const SGraphCanvasParams& In, SCompileGraphResult& Out)
    {
        FString Error;
        if (!SessionOps::CompileGraph(FStringView(In.Tab), Out.bSucceeded, Out.Log, Error))
        {
            return Error;
        }
        return {};
    }
}
