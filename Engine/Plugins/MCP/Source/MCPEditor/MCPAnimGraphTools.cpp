#include "MCPAnimGraphTools.h"

#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "Animation/AnimGraphOps.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Core/Object/Class.h"
#include "MCPGraphTools.h"
#include "MCPServer.h"
#include "MCPTextMatch.h"
#include "Session/SessionOps.h"
#include "Agent/AgentEntityToken.h"
#include "World/Entity/Components/AnimationGraphComponent.h"
#include "World/World.h"
#include "UI/Tools/NodeGraph/NodeGraphOps.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "UI/Tools/NodeGraph/Animation/AnimGraphDebugView.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphCompiler.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphNodeGraph.h"
#include "UI/Tools/NodeGraph/Animation/AnimStateTransition.h"

namespace Lumina::MCP
{
    namespace MCPAnimGraphToolsInternal
    {
        struct FAnimGraphTarget
        {
            CAnimationGraph* Asset  = nullptr;
            CEdNodeGraph*    Canvas = nullptr;
        };

        // A read never allocates a sub-graph canvas, while a write creates one it passes through.
        enum class EAnimGraphAccess : uint8
        {
            Read,
            Write,
        };

        bool ResolveAnimGraphCanvas(const FString& Guid, const TVector<int64>& GraphPath, EAnimGraphAccess Access,
            FAnimGraphTarget& Out, FString& OutError)
        {
            if (!ResolveEditableAsset(FStringView(Guid), Out.Asset, OutError))
            {
                return false;
            }

            CEdNodeGraph* Canvas = AnimGraphOps::FindOrCreateGraph(Out.Asset);
            if (Canvas == nullptr)
            {
                OutError = "That animation graph has no node graph and one could not be created.";
                return false;
            }

            for (const int64 NodeId : GraphPath)
            {
                CEdGraphNode* Node = NodeGraphOps::FindNode(Canvas, NodeId);
                if (Node == nullptr)
                {
                    OutError = Lumina::Format("GraphPath names node {}, which is not on that canvas.", NodeId);
                    return false;
                }

                CEdNodeGraph* SubGraph = Access == EAnimGraphAccess::Write
                    ? Node->GetEnterableSubGraph()
                    : Node->GetOwnedSubGraph();

                if (SubGraph == nullptr)
                {
                    OutError = Lumina::Format("Node {} ({}) has no canvas. State Machine and State nodes "
                        "create theirs on the first write through them.", NodeId, Node->GetNodeDisplayName());
                    return false;
                }

                Canvas = SubGraph;
            }

            Out.Canvas = Canvas;

            // A canvas the open editor has not visited yet would otherwise take this edit with no undo.
            if (Access == EAnimGraphAccess::Write)
            {
                SessionOps::AdoptNodeGraph(Out.Asset, Canvas);
            }
            return true;
        }

        bool SetAnimGraphPropertyFromJson(CObject* Object, const FString& Path, const FString& ValueJson,
            SAnimGraphPropertyResult& Out, FString& OutError)
        {
            FJsonValue Value;
            if (!FJsonValue::Parse(ValueJson, Value))
            {
                OutError = "Value is not JSON. Strings need quotes, so a quoted name rather than a bare word.";
                return false;
            }

            const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
                Object->GetClass(), Object, Object, FStringView(Path), Value, "Set Anim Graph Property (agent)");
            if (!Edit.IsValid())
            {
                OutError = Edit.Error;
                return false;
            }

            Out.Previous = Edit.Previous;
            Out.Current  = Edit.Current;
            return true;
        }

        FString DescribeAnimGraphCompileError(const EdNodeGraph::FError& Error)
        {
            if (Error.Node == nullptr)
            {
                return Lumina::Format("[{}] {}", Error.Name, Error.Description);
            }

            return Lumina::Format("[{}] {} (node {})", Error.Name, Error.Description, Error.Node->GetNodeID());
        }

        FString AddAnimGraphNode(const SAnimGraphNodeParams& In, const FAnimGraphTarget& Target, SAnimGraphNodeResult& Out)
        {
            CClass* NodeClass = NodeGraphOps::ResolveNodeType(Target.Canvas->GetClass(), FStringView(In.NodeType));
            if (NodeClass == nullptr)
            {
                return Lumina::Format(
                    "This canvas takes no node type named '{}'. Use animgraph.list_node_types.", In.NodeType);
            }

            CEdGraphNode* Node = NodeGraphOps::AddNode(Target.Canvas, NodeClass, In.X, In.Y);
            if (Node == nullptr)
            {
                return "The graph refused to create that node.";
            }

            Out.Id = Node->GetNodeID();
            CollectPins(Node, Out.Pins);

            MarkAssetDirty(Target.Asset);

            return {};
        }

        FString AnimGraphInstance(const SAnimGraphInstanceParams& In, SAnimGraphInstanceResult& Out)
        {
            FString Error;
            CWorld* World = SessionOps::GetSceneWorld(Error);
            ECS::FEntity Entity = ECS::NullEntity;
            if (World == nullptr || !Agent::FEntityTokens::Resolve(World->GetEntityRegistry(), FStringView(In.Entity), Entity, Error))
            {
                return Error;
            }

            const SAnimationGraphComponent* Component = World->GetEntityRegistry().TryGet<ECS::Read<SAnimationGraphComponent>>(Entity);
            const CAnimationGraph* Graph = Component != nullptr ? Component->Graph.Get() : nullptr;
            if (Graph == nullptr)
            {
                return "That entity has no animation graph.";
            }
            Out.AnimGraph = FString(*Graph->GetName().ToString());

            for (int32 i = 0; i < Graph->Inputs.Num(); ++i)
            {
                SAnimGraphInstanceInput& Info = Out.Inputs.EmplaceGetRef();
                Info.Name      = FString(*Graph->Inputs[i].Name.ToString());
                Info.Component = FString(*Graph->Inputs[i].Component.ToString());
                const CStruct* Struct = i < Graph->InputStructs.Num() ? Graph->InputStructs[i] : nullptr;
                Info.bTypeFound = Struct != nullptr;
                Info.bOnEntity  = Struct != nullptr && AnimGraphOps::FindInputComponent(*World, Entity, *Struct, Graph->Inputs[i].Lookup) != nullptr;
            }

            const FAnimGraphVMState& VMState = Component->VMState;
            for (int32 i = 0; i < Graph->Parameters.Num(); ++i)
            {
                SAnimGraphInstanceValue& Value = Out.Parameters.EmplaceGetRef();
                Value.Name      = FString(*Graph->Parameters[i].Name.ToString());
                Value.Value     = i < VMState.Parameters.Num() ? VMState.Parameters[i] : Graph->Parameters[i].DefaultValue;
                Value.bResolved = i < Graph->ParamBindings.Num() && Graph->ParamBindings[i].IsResolved();
            }
            for (int32 i = 0; i < Graph->ObjectParameters.Num(); ++i)
            {
                SAnimGraphInstanceValue& Value = Out.Parameters.EmplaceGetRef();
                Value.Name      = FString(*Graph->ObjectParameters[i].Name.ToString());
                const CObject* Object = i < VMState.ObjectParameters.Num() ? VMState.ObjectParameters[i].Get() : nullptr;
                Value.Object    = Object != nullptr ? FString(*Object->GetName().ToString()) : FString();
                Value.bResolved = i < Graph->ObjectParamBindings.Num() && Graph->ObjectParamBindings[i].IsResolved();
            }

            return {};
        }
    }
}

namespace Lumina
{
    FString CAnimGraphToolset::ListNodeTypes(const SListAnimGraphNodeTypesParams& In, SListAnimGraphNodeTypesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, In.GraphPath, EAnimGraphAccess::Read, Target, Error))
        {
            return Error;
        }

        for (CClass* Class : NodeGraphOps::GetPlaceableNodeTypes(Target.Canvas->GetClass()))
        {
            CEdGraphNode* CDO = Class->GetDefaultObject<CEdGraphNode>();
            if (CDO == nullptr)
            {
                continue;
            }

            SAnimGraphNodeTypeInfo Info;
            Info.Name        = FString(*Class->GetName().ToString());
            Info.DisplayName = FString(CDO->GetNodeDisplayName());
            Info.Category    = FString(*CDO->GetNodeCategory());
            Info.Description = FString(CDO->GetNodeTooltip());

            if (!ContainsText(FStringView(Info.Name), In.Contains)
                && !ContainsText(FStringView(Info.Category), In.Contains))
            {
                continue;
            }

            Out.Types.Add(Move(Info));
        }

        return {};
    }

    FString CAnimGraphToolset::Describe(const SAnimGraphCanvasParams& In, SDescribeAnimGraphResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, In.GraphPath, EAnimGraphAccess::Read, Target, Error))
        {
            return Error;
        }

        Out.Name        = FString(*Target.Asset->GetName().ToString());
        Out.CanvasClass = FString(*Target.Canvas->GetClass()->GetName().ToString());

        for (const TStrongObjectPtr<CEdGraphNode>& Node : Target.Canvas->Nodes)
        {
            if (!Node.IsValid())
            {
                continue;
            }

            SAnimGraphNodeInfo Info;
            Info.Id         = Node->GetNodeID();
            Info.Type       = FString(*Node->GetClass()->GetName().ToString());
            Info.Title      = Node->GetNodeTitleText();
            Info.bHasCanvas = Node->GetOwnedSubGraph() != nullptr;
            Info.X          = Node->GetNodeX();
            Info.Y          = Node->GetNodeY();

            CollectPins(Node.Get(), Info.Pins);

            FJsonValue Values;
            if (Agent::WriteStruct(Node->GetClass(), Node.Get(), Values).IsValid())
            {
                Info.Values = Values.ToString();
            }

            Out.Nodes.Add(Move(Info));
        }

        for (CAnimStateTransition* Transition : AnimGraphOps::GetTransitions(Target.Canvas))
        {
            SAnimGraphTransitionInfo Info;
            Info.FromNode = Transition->FromStateNodeID;
            Info.ToNode   = Transition->ToStateNodeID;

            FJsonValue Values;
            if (Agent::WriteStruct(Transition->GetClass(), Transition, Values).IsValid())
            {
                Info.Values = Values.ToString();
            }

            Out.Transitions.Add(Move(Info));
        }

        return {};
    }

    FString CAnimGraphToolset::Node(const SAnimGraphNodeParams& In, SAnimGraphNodeResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, In.GraphPath, EAnimGraphAccess::Write, Target, Error))
        {
            return Error;
        }

        if (In.Action == EAnimGraphNodeAction::Add)
        {
            return AddAnimGraphNode(In, Target, Out);
        }

        if (!RemoveGraphNode(Target.Canvas, In.Node, Error))
        {
            return Error;
        }

        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CAnimGraphToolset::Link(const SAnimGraphLinkParams& In)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, In.GraphPath, EAnimGraphAccess::Write, Target, Error))
        {
            return Error;
        }

        if (In.Action == EAnimGraphLinkAction::Connect)
        {
            if (!ConnectGraphPins(Target.Canvas, In.FromNode, In.FromPin, In.ToNode, In.ToPin, Error))
            {
                return Error;
            }

            MarkAssetDirty(Target.Asset);

            return {};
        }

        if (!DisconnectGraphPin(Target.Canvas, In.Node, In.Pin, Error))
        {
            return Error;
        }

        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CAnimGraphToolset::SetNodeProperty(const SSetAnimGraphNodePropertyParams& In, SAnimGraphPropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, In.GraphPath, EAnimGraphAccess::Write, Target, Error))
        {
            return Error;
        }

        CEdGraphNode* Node = NodeGraphOps::FindNode(Target.Canvas, In.Node);
        if (Node == nullptr)
        {
            return Lumina::Format("No node {} is on this canvas.", In.Node);
        }

        if (!SetAnimGraphPropertyFromJson(Node, In.Path, In.Value, Out, Error))
        {
            return Error;
        }

        NodeGraphOps::NotifyNodeValuesChanged(Target.Canvas);
        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CAnimGraphToolset::SetTransitionProperty(const SSetAnimGraphTransitionPropertyParams& In, SAnimGraphPropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, In.GraphPath, EAnimGraphAccess::Write, Target, Error))
        {
            return Error;
        }

        CAnimStateTransition* Found = nullptr;
        for (CAnimStateTransition* Transition : AnimGraphOps::GetTransitions(Target.Canvas))
        {
            if (Transition->FromStateNodeID == In.FromNode && Transition->ToStateNodeID == In.ToNode)
            {
                Found = Transition;
                break;
            }
        }

        if (Found == nullptr)
        {
            return Lumina::Format(
                "No transition runs from node {} to node {} on this canvas. "
                "animgraph.link the two states first.", In.FromNode, In.ToNode);
        }

        if (!SetAnimGraphPropertyFromJson(Found, In.Path, In.Value, Out, Error))
        {
            return Error;
        }

        NodeGraphOps::NotifyNodeValuesChanged(Target.Canvas);
        MarkAssetDirty(Target.Asset);

        return {};
    }

    FString CAnimGraphToolset::Compile(const SCompileAnimGraphParams& In, SAnimGraphCompileResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        FAnimGraphTarget Target;
        FString Error;
        if (!ResolveAnimGraphCanvas(In.AnimGraph, {}, EAnimGraphAccess::Write, Target, Error))
        {
            return Error;
        }

        FAnimationGraphCompiler Compiler;
        Out.bSucceeded = AnimGraphOps::Compile(Target.Asset,
            AnimGraphOps::FindOrCreateGraph(Target.Asset), Compiler);

        for (const EdNodeGraph::FError& Item : Compiler.GetErrors())
        {
            Out.Errors.Add(DescribeAnimGraphCompileError(Item));
        }

        for (const EdNodeGraph::FError& Item : Compiler.GetWarnings())
        {
            Out.Warnings.Add(DescribeAnimGraphCompileError(Item));
        }

        if (!Out.bSucceeded)
        {
            return Lumina::Format("Compile failed with {} error(s). {}",
                Out.Errors.Num(), Out.Errors.IsEmpty() ? FString() : Out.Errors[0]);
        }

        MarkAssetDirty(Target.Asset);

        FAnimGraphCrowdView Crowd;
        AnimGraphOps::BuildCrowdView(*Target.Asset, Compiler, Crowd);
        Out.bGpuCrowd = Target.Asset->bGpuCrowd;
        for (const auto& [Node, Fate] : Crowd.Skipped)
        {
            Out.CrowdSkipped.Add(Lumina::Format("{} ({})", Node->GetNodeTitleText(),
                Fate == EAnimCrowdNodeFate::Bypassed ? "passes its input through" : "feeds only skipped nodes"));
        }
        for (const CAnimation* Clip : Crowd.CpuClips)
        {
            Out.CrowdCpuClips.Add(Clip->GetName().ToString());
        }

        return {};
    }

    FString CAnimGraphToolset::Instance(const SAnimGraphInstanceParams& In, SAnimGraphInstanceResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPAnimGraphToolsInternal;
        return AnimGraphInstance(In, Out);
    }
}
