#include "EdNodeGraph.h"

#include "EdNodeGraphPrivate.h"
#include "EdGraphNode.h"
#include "EdNode_Comment.h"
#include "EdNode_Reroute.h"
#include "GraphAlgorithms.h"
#include "GraphNodeRegistry.h"
#include "Settings/EditorSettings.h"
#include "Core/Object/Class.h"
#include <Core/Reflection/Type/LuminaTypes.h>
#include "GraphNodeBuilder.h"
#include "imgui_internal.h"
#include "Core/Math/Math.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Core/Profiler/Profile.h"
#include "Core/Serialization/Structured/JsonStructuredArchive.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Containers/StringFormat.h"
#include "Core/Templates/IntegerCompare.h"

namespace Lumina
{
    // FullName becomes the emitted shader variable, so anything outside the identifier set collapses.
    static FString SanitizeNodeIdentifier(const FString& In)
    {
        FString Out = In;
        for (char& Char : Out)
        {
            const bool bLegal = (Char >= 'A' && Char <= 'Z')
                             || (Char >= 'a' && Char <= 'z')
                             || (Char >= '0' && Char <= '9')
                             || Char == '_';

            if (!bLegal)
            {
                Char = '_';
            }
        }

        return Out;
    }

    CEdNodeGraph::CEdNodeGraph()
    {
    }

    CEdNodeGraph::~CEdNodeGraph()
    {
    }

    void CEdNodeGraph::Initialize()
    {
    }

    void CEdNodeGraph::Shutdown()
    {
        // The tool owning that history is going away with the canvas.
        TransactionManager = nullptr;
        UndoImage = FNodeGraphImage();
    }

    void CEdNodeGraph::Serialize(FArchive& Ar)
    {
        Super::Serialize(Ar);
    }

    void CEdNodeGraph::PostLoad()
    {
        Super::PostLoad();
        
        TVector<TStrongObjectPtr<CEdGraphNode>> SavedNodes = Move(Nodes);
        TVector<uint32> SavedConnections = Move(Connections);
        Nodes.Reset();
        Connections.Reset();

        // Reconciling before the links are back would drop everything keyed off them.
        bIsPostLoading = true;

        for (const TStrongObjectPtr<CEdGraphNode>& Node : SavedNodes)
        {
            if (Node.IsValid())
            {
                AddNode(Node.Get());
            }
        }

        Connections = Move(SavedConnections);
        RelinkFromConnections();

        // The load's one reconcile, rebuilding Connections and re-matching link-keyed data against them.
        bIsPostLoading = false;
        ValidateGraph();
    }

    void CEdNodeGraph::ValidateGraph()
    {
        TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>> Links;
        CollectLinks(Links);

        Connections.Reset();
        Connections.Reserve(Links.Num() * 2);
        for (const auto& [InputPin, OutputPin] : Links)
        {
            Connections.Add(InputPin->PinID);
            Connections.Add(OutputPin->PinID);
        }
    }

    void CEdNodeGraph::RelinkFromConnections()
    {
        constexpr int32 kMaxNamedLostLinks = 8;

        THashMap<uint32, FEdNodeGraphPin*> Pins[(uint32)ENodePinDirection::Count];
        THashMap<uint32, FEdNodeGraphPin*> FormerPins;
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            for (uint32 Direction = 0; Direction < (uint32)ENodePinDirection::Count; ++Direction)
            {
                const TVector<TUniquePtr<FEdNodeGraphPin>>& NodePins = Direction == (uint32)ENodePinDirection::Input ? Node->GetInputPins() : Node->GetOutputPins();
                for (const TUniquePtr<FEdNodeGraphPin>& Pin : NodePins)
                {
                    Pins[Direction].TryAdd(Pin->PinID, Pin.Get());
                }
            }
            Node->CollectFormerPinIDs(FormerPins);
        }

        auto Resolve = [&](uint32 ID, ENodePinDirection Direction) -> FEdNodeGraphPin*
        {
            if (FEdNodeGraphPin* const* Live = Pins[(uint32)Direction].Find(ID))
            {
                return *Live;
            }
            FEdNodeGraphPin* const* Former = FormerPins.Find(ID);
            return Former != nullptr && (bool)(*Former)->bInputPin == (Direction == ENodePinDirection::Input) ? *Former : nullptr;
        };

        int32   LostLinks = 0;
        FString LostEnds;
        for (int32 i = 0; i + 1 < Connections.Num(); i += 2)
        {
            FEdNodeGraphPin* InputPin  = Resolve(Connections[i], ENodePinDirection::Input);
            FEdNodeGraphPin* OutputPin = Resolve(Connections[i + 1], ENodePinDirection::Output);

            if (!InputPin || !OutputPin)
            {
                // Named by the end that survived, since the missing pin left only an id behind.
                const FEdNodeGraphPin* Survivor = InputPin != nullptr ? InputPin : OutputPin;
                if (Survivor != nullptr && ++LostLinks <= kMaxNamedLostLinks)
                {
                    LostEnds += Format("{}'{}' on '{}'", LostEnds.IsEmpty() ? "" : ", ", Survivor->GetPinName(), Survivor->GetOwningNode()->GetNodeTitleText());
                }
                else if (Survivor == nullptr)
                {
                    ++LostLinks;
                }
                continue;
            }

            if (InputPin->OwningNode == OutputPin->OwningNode)
            {
                continue;
            }

            if (InputPin->HasConnection() && !GetSchema().AllowsMultipleConnections(InputPin))
            {
                continue;
            }

            OutputPin->AddConnection(InputPin);
            InputPin->AddConnection(OutputPin);
        }

        if (LostLinks > 0)
        {
            LOG_WARN("Node graph '{}' dropped {} saved link(s) whose pin no longer exists{}{}. A node keeps a renamed pin's links by listing the old name in GetPinRenames.",
                GetName(), LostLinks, LostEnds.IsEmpty() ? "" : ", last wired to ", LostEnds);
        }
    }

    CPackage* CEdNodeGraph::GetNodeOuter()
    {
        return GetPackage();
    }

    CEdGraphNode* CEdNodeGraph::InsertRerouteOnLink(FEdNodeGraphPin* OutputPin, FEdNodeGraphPin* InputPin, ImVec2 CanvasPos)
    {
        if (OutputPin == nullptr || InputPin == nullptr)
        {
            return nullptr;
        }

        CClass* RerouteClass = GetRerouteNodeClass();
        if (RerouteClass == nullptr)
        {
            return nullptr;
        }

        CEdGraphNode* RerouteNode = CreateNode(RerouteClass);
        if (RerouteNode == nullptr)
        {
            return nullptr;
        }

        FEdNodeGraphPin* RerouteIn  = RerouteNode->GetInputPins().IsEmpty()  ? nullptr : RerouteNode->GetInputPins()[0].Get();
        FEdNodeGraphPin* RerouteOut = RerouteNode->GetOutputPins().IsEmpty() ? nullptr : RerouteNode->GetOutputPins()[0].Get();
        if (RerouteIn == nullptr || RerouteOut == nullptr)
        {
            return RerouteNode;
        }

        // Break the original wire and rebuild it as Source -> RerouteIn, RerouteOut -> Target.
        OutputPin->DisconnectFrom(InputPin);

        OutputPin->AddConnection(RerouteIn);
        RerouteIn->AddConnection(OutputPin);

        RerouteOut->AddConnection(InputPin);
        InputPin->AddConnection(RerouteOut);

        RerouteNode->SetGridPos(CanvasPos.x - NodeGraphPrivate::kRerouteKnotRadius, CanvasPos.y - NodeGraphPrivate::kRerouteKnotRadius);
        PruneZipTies();
        ValidateGraph();
        return RerouteNode;
    }

    uint64 CEdNodeGraph::GetTreeContentVersion() const
    {
        THashSet<const CEdNodeGraph*> Visited;
        return AccumulateTreeContentVersion(Visited);
    }

    uint64 CEdNodeGraph::AccumulateTreeContentVersion(THashSet<const CEdNodeGraph*>& Visited) const
    {
        if (!Visited.TryAdd(this))
        {
            return 0;
        }

        uint64 Version = ContentVersion;

        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (!Node.IsValid())
            {
                continue;
            }

            if (const CEdNodeGraph* SubGraph = Node->GetOwnedSubGraph())
            {
                Version += SubGraph->AccumulateTreeContentVersion(Visited);
            }
        }

        return Version;
    }

    uint32 CEdNodeGraph::UnaliasSubGraphs(THashSet<CEdNodeGraph*>& Visited)
    {
        uint32 Repaired = 0;

        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (!Node.IsValid())
            {
                continue;
            }

            CEdNodeGraph* SubGraph = Node->GetOwnedSubGraph();
            if (SubGraph == nullptr)
            {
                continue;
            }

            if (!Visited.TryAdd(SubGraph))
            {
                if (CEdNodeGraph* Fresh = Node->AllocateOwnedSubGraph())
                {
                    Fresh->ImportNodes(SubGraph->ExportAllNodes(), ImVec2(0.0f, 0.0f), EGraphImport::Whole);
                }
                ++Repaired;

                SubGraph = Node->GetOwnedSubGraph();
                if (SubGraph == nullptr || !Visited.TryAdd(SubGraph))
                {
                    continue;
                }
            }

            Repaired += SubGraph->UnaliasSubGraphs(Visited);
        }

        return Repaired;
    }

    void CEdNodeGraph::CollectContributingNodes(THashSet<CEdGraphNode*>& OutContributing) const
    {
        for (const auto& NodeRef : Nodes)
        {
            CEdGraphNode* Node = NodeRef.Get();
            if (Node != nullptr && IsGraphRootNode(Node))
            {
                GraphAlgorithms::CollectReachableFromRoot(Node, OutContributing);
            }
        }
    }

    void CEdNodeGraph::CollectDeadNodes(TVector<CEdGraphNode*>& OutDead) const
    {
        OutDead.Reset();

        THashSet<CEdGraphNode*> Contributing;
        CollectContributingNodes(Contributing);

        // With no roots there is no way to tell live from dead, and reporting all of them would be worse.
        if (Contributing.IsEmpty())
        {
            return;
        }

        for (const auto& NodeRef : Nodes)
        {
            CEdGraphNode* Node = NodeRef.Get();
            if (Node != nullptr && !Node->IsCommentNode() && !Contributing.Contains(Node))
            {
                OutDead.Add(Node);
            }
        }
    }

    FEdNodeGraphPin* CEdNodeGraph::FindPinByGUID(uint32 PinID) const
    {
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (!Node.IsValid())
            {
                continue;
            }

            for (uint32 Direction = 0; Direction < (uint32)ENodePinDirection::Count; ++Direction)
            {
                if (FEdNodeGraphPin* Pin = Node->GetPin(PinID, (ENodePinDirection)Direction))
                {
                    return Pin;
                }
            }
        }

        return nullptr;
    }

    uint64 CEdNodeGraph::MakeLinkID(const FEdNodeGraphPin* InputPin, const FEdNodeGraphPin* OutputPin)
    {
        return ((uint64)OutputPin->GetPinGUID() << 32) | (uint64)InputPin->GetPinGUID();
    }

    void CEdNodeGraph::CollectLinks(TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& OutLinks) const
    {
        OutLinks.Reset();
        OutLinks.Reserve(Nodes.Num() * 2);
        for (const auto& NodeRef : Nodes)
        {
            for (const auto& InputPinRef : NodeRef->GetInputPins())
            {
                FEdNodeGraphPin* InputPin = InputPinRef.Get();
                for (FEdNodeGraphPin* Connection : InputPin->GetConnections())
                {
                    OutLinks.Emplace(InputPin, Connection);
                }
            }
        }
    }

    void CEdNodeGraph::CollectClassesAccepting(FEdNodeGraphPin* SourcePin, THashSet<CClass*>& OutClasses)
    {
        for (CClass* NodeClass : GetSupportedNodes())
        {
            TStrongObjectPtr<CEdGraphNode> Probe(NewObject<CEdGraphNode>(NodeClass));
            Probe->OwningGraph = this;
            Probe->BuildNode();
            if (FindAutoConnectPin(Probe.Get(), SourcePin) != nullptr)
            {
                OutClasses.Add(NodeClass);
            }
        }
    }

    CEdGraphNode* CEdNodeGraph::CreateNode(CClass* NodeClass, FName Variant)
    {
        TStrongObjectPtr<CEdGraphNode> NewNode = NewObject<CEdGraphNode>(NodeClass, GetNodeOuter());
        if (!Variant.IsNone())
        {
            NewNode->ApplyVariant(Variant);
        }
        AddNode(NewNode.Get());
        return NewNode.Get();
    }

    CEdGraphNode* CEdNodeGraph::FindNode(int64 InNodeID) const
    {
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (Node.IsValid() && Node->GetNodeID() == InNodeID)
            {
                return Node.Get();
            }
        }
        return nullptr;
    }

    const THashSet<CClass*>& CEdNodeGraph::GetSupportedNodes()
    {
        FGraphNodeRegistry& Registry = FGraphNodeRegistry::Get();

        // So a graph left open across a plugin load picks up that plugin's nodes.
        if (!bSupportedNodesBuilt || SupportedNodesGeneration != Registry.GetGeneration())
        {
            bSupportedNodesBuilt    = true;
            SupportedNodesGeneration = Registry.GetGeneration();

            // A union, since RegisterGraphNode adds per-instance entries the shared cache knows nothing about.
            const THashSet<CClass*>& Discovered = Registry.GetNodesForGraphClass(GetClass());
            SupportedNodes.Append(Discovered);
        }

        return SupportedNodes;
    }

    void CEdNodeGraph::RegisterGraphNode(CClass* InClass)
    {
        if (!SupportedNodes.Contains(InClass))
        {
            SupportedNodes.TryAdd(InClass);
        }
    }

    FEdNodeGraphPin* CEdNodeGraph::FindAutoConnectPin(CEdGraphNode* NewNode, FEdNodeGraphPin* SourcePin) const
    {
        if (NewNode == nullptr || SourcePin == nullptr)
        {
            return nullptr;
        }

        const FEdGraphSchema& Schema = GetSchema();
        const bool bSourceIsInput = SourcePin->bInputPin;
        const TVector<TUniquePtr<FEdNodeGraphPin>>& Candidates = bSourceIsInput
            ? NewNode->GetOutputPins()
            : NewNode->GetInputPins();

        for (const TUniquePtr<FEdNodeGraphPin>& Candidate : Candidates)
        {
            if (!Candidate.IsValid() || Candidate->IsDisabled())
            {
                continue;
            }

            FEdNodeGraphPin* From = bSourceIsInput ? Candidate.Get() : SourcePin;
            FEdNodeGraphPin* To   = bSourceIsInput ? SourcePin : Candidate.Get();
            if (Schema.CanCreateConnection(From, To))
            {
                return Candidate.Get();
            }
        }

        return nullptr;
    }

    void CEdNodeGraph::TryAutoConnect(FEdNodeGraphPin* SourcePin, FEdNodeGraphPin* TargetPin)
    {
        if (SourcePin == nullptr || TargetPin == nullptr)
        {
            return;
        }

        const bool bSourceIsInput = SourcePin->bInputPin;
        ConnectPins(bSourceIsInput ? TargetPin : SourcePin, bSourceIsInput ? SourcePin : TargetPin);
    }

    int64 CEdNodeGraph::GenerateUniqueNodeID(int64 PreferredID) const
    {
        const auto IsTaken = [this](int64 Candidate)
        {
            for (const TStrongObjectPtr<CEdGraphNode>& Existing : Nodes)
            {
                if (Existing.IsValid() && Existing->GetNodeID() == Candidate)
                {
                    return true;
                }
            }
            return false;
        };

        // A deserialized node keeps its ID so links and saved positions still resolve.
        if (PreferredID != 0 && !IsTaken(PreferredID))
        {
            return PreferredID;
        }

        // 0 is the unassigned sentinel AddNode tests against, so a node holding it would be re-rolled.
        for (int32 Attempt = 0; Attempt < 64; ++Attempt)
        {
            const int64 Candidate = (int64)Math::RandRange(1u, UINT32_MAX);
            if (!IsTaken(Candidate))
            {
                return Candidate;
            }
        }

        // Unreachable in practice against a 32-bit space, but a scan cannot fail where a roll can.
        int64 Sequential = 1;
        while (IsTaken(Sequential))
        {
            ++Sequential;
        }

        return Sequential;
    }

    uint64 CEdNodeGraph::AddNode(CEdGraphNode* InNode)
    {
        // A duplicate ID silently merges two nodes' interaction state rather than failing outright.
        const int64 NodeID = GenerateUniqueNodeID(InNode->NodeID);

        if (InNode->NodeID != 0 && NodeID != InNode->NodeID)
        {
            LOG_WARN("Node graph: '{}' was added with an already-used node ID {}; reassigned to {}. "
                     "Saved links referencing the old ID will not resolve.",
                     InNode->GetNodeDisplayName(), InNode->NodeID, NodeID);
        }

        InNode->PinHashName = FString(InNode->GetNodeDisplayName()) + "_" + Format("{}", NodeID);
        InNode->CodegenIndex = NextCodegenIndex++;
        InNode->FullName = SanitizeNodeIdentifier(FString(InNode->GetNodeDisplayName()) + "_" + Format("{}", InNode->CodegenIndex));
        InNode->NodeID = NodeID;
        InNode->OwningGraph = this;

        Nodes.Add(InNode);

        if (!InNode->bWasBuild)
        {
            InNode->BuildNode();
            InNode->bWasBuild = true;
        }

        NotifyContentChanged();
        if (!bIsPostLoading)
        {
            ValidateGraph();
        }

        return NodeID;
    }

    CEdGraphNode* CEdNodeGraph::SpawnNode(CClass* NodeClass, float X, float Y, FName Variant)
    {
        if (NodeClass == nullptr)
        {
            return nullptr;
        }

        CEdGraphNode* Node = CreateNode(NodeClass, Variant);
        if (Node != nullptr)
        {
            Node->SetGridPos(X, Y);
        }

        return Node;
    }

    bool CEdNodeGraph::RemoveNodes(const TVector<CEdGraphNode*>& InNodes, FString* OutError)
    {
        for (CEdGraphNode* Node : InNodes)
        {
            const bool bInGraph = Node != nullptr
                && Algo::FindIf(Nodes, [Node](const TStrongObjectPtr<CEdGraphNode>& N) { return N.Get() == Node; }) != Nodes.end();
            if (!bInGraph)
            {
                if (OutError)
                {
                    *OutError = "That node is not in this graph.";
                }
                return false;
            }

            if (!Node->IsDeletable())
            {
                if (OutError)
                {
                    *OutError = Format("{} belongs to the graph itself, so it cannot be removed.", Node->GetNodeDisplayName());
                }
                return false;
            }
        }

        for (CEdGraphNode* Node : InNodes)
        {
            // Held until the loop is done with it, since erasing drops what may be the last reference.
            TStrongObjectPtr<CEdGraphNode> Keep = Node;

            if (PreNodeDeletedCallback)
            {
                PreNodeDeletedCallback(Node);
            }

            for (const TUniquePtr<FEdNodeGraphPin>& Pin : Node->GetInputPins())
            {
                Pin->ClearConnections();
            }
            for (const TUniquePtr<FEdNodeGraphPin>& Pin : Node->GetOutputPins())
            {
                Pin->ClearConnections();
            }

            Nodes.RemoveAll([Node](const TStrongObjectPtr<CEdGraphNode>& N) { return N.Get() == Node; });
        }

        NotifyContentChanged();
        PruneZipTies();
        ValidateGraph();
        return true;
    }

    bool CEdNodeGraph::ConnectPins(FEdNodeGraphPin* Output, FEdNodeGraphPin* Input, FString* OutError)
    {
        auto Fail = [OutError](const FString& Message)
        {
            if (OutError)
            {
                *OutError = Message;
            }
            return false;
        };

        if (Output == nullptr || Input == nullptr)
        {
            return Fail("A connection needs both pins.");
        }

        if (Output->bInputPin || !Input->bInputPin)
        {
            return Fail("A connection runs from an output pin to an input pin.");
        }

        if (Output->IsDisabled() || Input->IsDisabled())
        {
            return Fail("One of those pins is disabled.");
        }

        const FEdGraphSchema& Schema = GetSchema();
        FString Refusal;
        if (!Schema.CanCreateConnection(Output, Input, &Refusal))
        {
            return Fail(Format("'{}' and '{}' cannot be connected. {}", Output->GetPinName(), Input->GetPinName(),
                Refusal.IsEmpty() ? FString("The graph refuses that pairing.") : Refusal));
        }

        const TVector<FEdNodeGraphPin*> Existing = Input->GetConnections();
        if (Algo::Find(Existing, Output) != Existing.end())
        {
            return true;
        }

        // An input holding a second link is unrepresentable in the editor and loses one on reload.
        if (Input->HasConnection() && !Schema.AllowsMultipleConnections(Input))
        {
            Input->ClearConnections();
        }

        Output->AddConnection(Input);
        Input->AddConnection(Output);

        NotifyContentChanged();
        PruneZipTies();
        ValidateGraph();
        return true;
    }

    void CEdNodeGraph::BreakPinLinks(FEdNodeGraphPin* Pin)
    {
        if (Pin == nullptr || !Pin->HasConnection())
        {
            return;
        }

        Pin->ClearConnections();
        NotifyContentChanged();
        PruneZipTies();
        ValidateGraph();
    }

    void CEdNodeGraph::BreakLink(FEdNodeGraphPin* PinA, FEdNodeGraphPin* PinB)
    {
        if (PinA == nullptr || PinB == nullptr)
        {
            return;
        }

        PinA->RemoveConnection(PinB);
        PinB->RemoveConnection(PinA);
        NotifyContentChanged();
        PruneZipTies();
        ValidateGraph();
    }

    void CEdNodeGraph::MoveNode(CEdGraphNode* Node, float X, float Y)
    {
        if (Node == nullptr)
        {
            return;
        }

        Node->SetGridPos(X, Y);
        bLayoutChangedSinceImage = true;
    }
}
