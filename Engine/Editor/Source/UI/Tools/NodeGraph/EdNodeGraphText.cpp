#include "EdNodeGraph.h"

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
    // Matched by name, since a lazily rebuilt pin set would make an index match wire the wrong pin.
    static CEdNodeGraphPin* FindPinByName(CEdGraphNode* Node, const FString& Name, ENodePinDirection Direction)
    {
        if (Node == nullptr)
        {
            return nullptr;
        }

        const TVector<TStrongObjectPtr<CEdNodeGraphPin>>& Pins = Direction == ENodePinDirection::Input
            ? Node->GetInputPins()
            : Node->GetOutputPins();

        for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : Pins)
        {
            if (Pin.IsValid() && Pin->GetPinName() == Name)
            {
                return Pin.Get();
            }
        }
        return nullptr;
    }

    static constexpr const char* GGraphTextType    = "LuminaGraphNodes";
    static constexpr int32       GGraphTextVersion = 1;

    // Position and id travel beside the properties, so the record holds only the node's own settings.
    static constexpr const char* GNodePlacementProperties[] = { "GridX", "GridY", "NodeID" };

    static bool IsGraphText(const FJsonValue& Exported)
    {
        const FJsonValue* Type = Exported.Find("Type");
        return Type != nullptr && Type->AsString() == FStringView(GGraphTextType);
    }

    static FJsonValue ExportLink(const CEdNodeGraphPin* Output, const CEdNodeGraphPin* Input)
    {
        FJsonValue Link = FJsonValue::MakeObject();
        Link.Set("From", FJsonValue(Output->GetOwningNode()->GetNodeID()));
        Link.Set("Output", FJsonValue(Output->GetPinName()));
        Link.Set("To", FJsonValue(Input->GetOwningNode()->GetNodeID()));
        Link.Set("Input", FJsonValue(Input->GetPinName()));
        return Link;
    }

    // The pasted output and input pins an exported link names, or a null pair when either end did not paste.
    static TPair<CEdNodeGraphPin*, CEdNodeGraphPin*> ImportLink(const FJsonValue& Link, const THashMap<int64, CEdGraphNode*>& Created)
    {
        auto From = Created.Find(Link.GetValue<int64>("From", 0));
        auto To   = Created.Find(Link.GetValue<int64>("To", 0));
        if (From == nullptr || To == nullptr)
        {
            return { nullptr, nullptr };
        }
        return { FindPinByName(*From, Link.GetString("Output"), ENodePinDirection::Output),
                 FindPinByName(*To, Link.GetString("Input"), ENodePinDirection::Input) };
    }

    FJsonValue CEdNodeGraph::ExportNodes(const TVector<CEdGraphNode*>& SourceNodes, ImVec2 Pivot) const
    {
        THashSet<int64> NodeIDs;
        for (const CEdGraphNode* Node : SourceNodes)
        {
            if (Node != nullptr)
            {
                NodeIDs.Add(Node->GetNodeID());
            }
        }

        FJsonValue ExportedNodes = FJsonValue::MakeArray();
        FJsonValue Links         = FJsonValue::MakeArray();
        for (CEdGraphNode* Node : SourceNodes)
        {
            if (Node == nullptr)
            {
                continue;
            }

            FJsonValue Properties;
            FJsonStructuredArchive::SaveStruct(Properties, Node->GetClass(), Node, true);
            for (const char* Placement : GNodePlacementProperties)
            {
                Properties.Remove(Placement);
            }

            FJsonValue Exported = FJsonValue::MakeObject();
            Exported.Set("Class", FJsonValue(Node->GetClass()->GetName().ToString()));
            Exported.Set("Id", FJsonValue(Node->GetNodeID()));
            Exported.Set("X", FJsonValue(FJsonLeafArchive::ShortestDouble(Node->GetNodeX() - Pivot.x)));
            Exported.Set("Y", FJsonValue(FJsonLeafArchive::ShortestDouble(Node->GetNodeY() - Pivot.y)));
            const CEdNodeGraph* SubGraph = Node->GetOwnedSubGraph();
            if (SubGraph != nullptr)
            {
                // The field naming the original's canvas would only alias it, since SubGraph carries the copy.
                const FString SubGraphGuid = SubGraph->GetGUID().ToString();
                for (int32 Index = Properties.Num() - 1; Index >= 0; --Index)
                {
                    if (Properties.Members()[Index].Value.AsString() == SubGraphGuid.View())
                    {
                        Properties.RemoveAt(Index);
                    }
                }
            }
            Exported.Set("Properties", Move(Properties));
            if (SubGraph != nullptr)
            {
                Exported.Set("SubGraph", SubGraph->ExportAllNodes());
            }
            ExportedNodes.Add(Move(Exported));

            // Walking input pins visits each link once, and a link leaving the set would hang the copy off the original's neighbor.
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Input : Node->GetInputPins())
            {
                if (!Input.IsValid())
                {
                    continue;
                }

                for (CEdNodeGraphPin* Upstream : Input->GetConnections())
                {
                    if (Upstream == nullptr || !NodeIDs.Contains(Upstream->GetOwningNode()->GetNodeID()))
                    {
                        continue;
                    }

                    Links.Add(ExportLink(Upstream, Input.Get()));
                }
            }
        }

        // Extras belong to the graph the nodes came from, which a cross-graph clone does not share.
        const CEdNodeGraph* SourceGraph = SourceNodes.IsEmpty() || SourceNodes[0] == nullptr || SourceNodes[0]->GetOwningGraph() == nullptr
            ? this : SourceNodes[0]->GetOwningGraph();
        FJsonValue Extras = FJsonValue::MakeObject();
        SourceGraph->ExportExtras(NodeIDs, Extras);

        // A tie travels with whichever of its wires the set holds both ends of.
        THashMap<uint32, const CEdNodeGraphPin*> CopiedPins;
        for (const CEdGraphNode* Node : SourceNodes)
        {
            if (Node == nullptr)
            {
                continue;
            }
            for (const auto* Pins : { &Node->GetInputPins(), &Node->GetOutputPins() })
            {
                for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : *Pins)
                {
                    if (Pin.IsValid())
                    {
                        CopiedPins.TryAdd(Pin->GetPinGUID(), Pin.Get());
                    }
                }
            }
        }
        FJsonValue ZipTieList = FJsonValue::MakeArray();
        for (const SGraphZipTie& Tie : SourceGraph->ZipTies)
        {
            FJsonValue Wires = FJsonValue::MakeArray();
            for (int32 Pair = 0; Pair + 1 < Tie.Links.Num(); Pair += 2)
            {
                auto Output = CopiedPins.Find(Tie.Links[Pair]);
                auto Input  = CopiedPins.Find(Tie.Links[Pair + 1]);
                if (Output != nullptr && Input != nullptr)
                {
                    Wires.Add(ExportLink(*Output, *Input));
                }
            }
            if (!Wires.IsEmpty())
            {
                FJsonValue ExportedTie = FJsonValue::MakeObject();
                ExportedTie.Set("X", FJsonValue(FJsonLeafArchive::ShortestDouble(Tie.X - Pivot.x)));
                ExportedTie.Set("Y", FJsonValue(FJsonLeafArchive::ShortestDouble(Tie.Y - Pivot.y)));
                ExportedTie.Set("Links", Move(Wires));
                ZipTieList.Add(Move(ExportedTie));
            }
        }

        FJsonValue Exported = FJsonValue::MakeObject();
        Exported.Set("Type", FJsonValue(GGraphTextType));
        Exported.Set("Version", FJsonValue(GGraphTextVersion));
        Exported.Set("Graph", FJsonValue(SourceGraph->GetClass()->GetName().ToString()));
        Exported.Set("Nodes", Move(ExportedNodes));
        Exported.Set("Links", Move(Links));
        if (!ZipTieList.IsEmpty())
        {
            Exported.Set("ZipTies", Move(ZipTieList));
        }
        if (!Extras.IsEmpty())
        {
            Exported.Set("Extras", Move(Extras));
        }
        return Exported;
    }

    FJsonValue CEdNodeGraph::ExportAllNodes() const
    {
        TVector<CEdGraphNode*> All;
        All.Reserve(Nodes.Num());
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (Node.IsValid())
            {
                All.Add(Node.Get());
            }
        }
        return ExportNodes(All, ImVec2(0.0f, 0.0f));
    }

    THashMap<int64, CEdGraphNode*> CEdNodeGraph::ImportNodes(const FJsonValue& Exported, ImVec2 Offset, EGraphImport Mode)
    {
        THashMap<int64, CEdGraphNode*> Created;
        const FJsonValue* ExportedNodes = Exported.Find("Nodes");
        if (!IsGraphText(Exported) || ExportedNodes == nullptr || !ExportedNodes->IsArray())
        {
            return Created;
        }

        const bool bPaste = Mode == EGraphImport::Paste;
        uint32 Rejected = 0;
        for (const FJsonValue& ExportedNode : ExportedNodes->AsArray())
        {
            // The text can come from anywhere, so a nested canvas checks the node family and a paste the palette as well.
            CClass* NodeClass = FindObject<CClass>(FName(ExportedNode.GetString("Class")));
            const bool bNodeClass = NodeClass != nullptr && NodeClass->IsChildOf(CEdGraphNode::StaticClass());
            const bool bAccepted  = bNodeClass && (GetSupportedNodes().Contains(NodeClass)
                || (!bPaste && NodeClass->GetDefaultObject<CEdGraphNode>()->IsSupportedInGraph(GetClass())));
            if (!bAccepted)
            {
                ++Rejected;
                continue;
            }

            // Loaded before AddNode builds the pins, as a saved graph loads, so variant and dynamic pins come back.
            TStrongObjectPtr<CEdGraphNode> Node = NewObject<CEdGraphNode>(NodeClass, GetNodeOuter());
            if (const FJsonValue* Properties = ExportedNode.Find("Properties"))
            {
                FJsonValue Record = *Properties;
                FJsonStructuredArchive::LoadStruct(Record, NodeClass, Node.Get(), true);
            }
            AddNode(Node.Get());
            Node->SetGridPos(ExportedNode.GetValue<float>("X", 0.0f) + Offset.x, ExportedNode.GetValue<float>("Y", 0.0f) + Offset.y);

            // Filled before any EnsureSetup, so the copied Output or Entry node is not joined by a second one.
            if (const FJsonValue* SubGraph = ExportedNode.Find("SubGraph"))
            {
                if (CEdNodeGraph* Fresh = Node->AllocateOwnedSubGraph())
                {
                    Fresh->ImportNodes(*SubGraph, ImVec2(0.0f, 0.0f), EGraphImport::Whole);
                }
            }

            Created.TryAdd(ExportedNode.GetValue<int64>("Id", 0), Node.Get());
            if (bPaste)
            {
                Editor.SelectNode(Node->GetNodeID(), true);
            }
        }

        if (const FJsonValue* Links = Exported.Find("Links"); Links != nullptr && Links->IsArray())
        {
            // Held to the same rules as a dragged wire, so edited text cannot pair pins the graph refuses.
            const FEdGraphSchema& Schema = GetSchema();
            for (const FJsonValue& Link : Links->AsArray())
            {
                const auto [Output, Input] = ImportLink(Link, Created);
                const bool bAllowed = Output != nullptr && Input != nullptr && Schema.CanCreateConnection(Output, Input)
                                   && (!Input->HasConnection() || Schema.AllowsMultipleConnections(Input));
                if (bAllowed)
                {
                    Output->AddConnection(Input);
                    Input->AddConnection(Output);
                }
            }
        }

        ValidateGraph();

        if (const FJsonValue* ZipTieList = Exported.Find("ZipTies"); ZipTieList != nullptr && ZipTieList->IsArray())
        {
            for (const FJsonValue& Tie : ZipTieList->AsArray())
            {
                TVector<TPair<CEdNodeGraphPin*, CEdNodeGraphPin*>> Wires;
                for (const FJsonValue& Link : Tie["Links"].AsArray())
                {
                    const auto [Output, Input] = ImportLink(Link, Created);
                    if (Output != nullptr && Input != nullptr)
                    {
                        Wires.Add({ Input, Output });
                    }
                }
                AddZipTie(Wires, ImVec2(Tie.GetValue<float>("X", 0.0f) + Offset.x, Tie.GetValue<float>("Y", 0.0f) + Offset.y));
            }
        }

        if (const FJsonValue* Extras = Exported.Find("Extras"))
        {
            ImportExtras(*Extras, Created);
        }

        if (bPaste && Rejected > 0)
        {
            ImGuiX::Notifications::NotifyWarning("Skipped {0} node(s) this graph does not support.", Rejected);
        }
        return Created;
    }

    THashMap<CEdGraphNode*, CEdGraphNode*> CEdNodeGraph::CloneNodes(const TVector<CEdGraphNode*>& SourceNodes, ImVec2 Delta)
    {
        const THashMap<int64, CEdGraphNode*> Created = ImportNodes(ExportNodes(SourceNodes, ImVec2(0.0f, 0.0f)), Delta, EGraphImport::Paste);

        THashMap<CEdGraphNode*, CEdGraphNode*> Clones;
        Clones.Reserve(Created.Num());
        for (CEdGraphNode* Source : SourceNodes)
        {
            if (Source == nullptr)
            {
                continue;
            }
            if (const auto Found = Created.Find(Source->GetNodeID()))
            {
                Clones.TryAdd(Source, *Found);
            }
        }
        return Clones;
    }

    void CEdNodeGraph::CollectSelectedNodesForClone(TVector<CEdGraphNode*>& OutNodes, ImVec2& OutPivot)
    {
        OutNodes.Reset();
        OutPivot = ImVec2(0.0f, 0.0f);

        ImRect Bounds(ImVec2(FLT_MAX, FLT_MAX), ImVec2(-FLT_MAX, -FLT_MAX));
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Nodes)
        {
            CEdGraphNode* Node = NodeRef.Get();
            if (Node == nullptr || !Node->IsDeletable() || !Editor.IsNodeSelected(Node->GetNodeID()))
            {
                continue;
            }

            OutNodes.Add(Node);
            Bounds.Add(GetNodeBounds(Node));
        }

        if (!OutNodes.IsEmpty())
        {
            OutPivot = Bounds.GetCenter();
        }
    }

    FString CEdNodeGraph::CopyToClipboard(const TVector<int64>& NodeIDs)
    {
        if (!NodeIDs.IsEmpty())
        {
            Editor.ClearSelection();
            for (int64 NodeID : NodeIDs)
            {
                Editor.SelectNode(NodeID, true);
            }
        }

        TVector<CEdGraphNode*> Selected;
        ImVec2 Pivot;
        CollectSelectedNodesForClone(Selected, Pivot);
        if (Selected.IsEmpty())
        {
            return FString();
        }

        const FString Text = ExportNodes(Selected, Pivot).ToString(2);
        ImGui::SetClipboardText(*Text);
        return Text;
    }

    THashMap<int64, CEdGraphNode*> CEdNodeGraph::PasteText(FStringView Text, ImVec2 CanvasPos)
    {
        const char* Clipboard = Text.IsEmpty() ? ImGui::GetClipboardText() : nullptr;
        const FStringView Source = Text.IsEmpty() ? FStringView(Clipboard != nullptr ? Clipboard : "") : Text;

        // Anything else on the clipboard, such as a copied sentence, is not a paste for the canvas.
        FJsonValue Exported;
        if (!FJsonValue::Parse(Source, Exported) || !IsGraphText(Exported))
        {
            return {};
        }

        Editor.ClearSelection();
        SetPendingEditLabel("Paste Nodes");
        return ImportNodes(Exported, CanvasPos, EGraphImport::Paste);
    }
}
