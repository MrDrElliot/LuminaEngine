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
    ImRect CEdNodeGraph::GetNodeBounds(const CEdGraphNode* Node) const
    {
        const ImVec2 Min(Node->GetNodeX(), Node->GetNodeY());
        return ImRect(Min, Min + Editor.GetNodeSize(Node->GetNodeID()));
    }

    void CEdNodeGraph::AlignSelectedNodes(ENodeAlignment Alignment)
    {
        struct FEntry
        {
            CEdGraphNode* Node;
            ImVec2        Pos;
            ImVec2        Size;
        };

        TVector<FEntry> Entries;
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Nodes)
        {
            // A comment frames other nodes, so lining it up with them would only pull it off what it describes.
            CEdGraphNode* Node = NodeRef.Get();
            if (Node != nullptr && !Node->IsCommentNode() && Editor.IsNodeSelected(Node->GetNodeID()))
            {
                Entries.Emplace(Node, ImVec2(Node->GetNodeX(), Node->GetNodeY()), Editor.GetNodeSize(Node->GetNodeID()));
            }
        }

        const int32 Count        = Entries.Num();
        const bool  bDistributeX = Alignment == ENodeAlignment::DistributeX;
        const bool  bDistributeY = Alignment == ENodeAlignment::DistributeY;
        if (Count < ((bDistributeX || bDistributeY) ? 3 : 2))
        {
            return;
        }

        SetPendingEditLabel("Align Nodes");
        NotifyCosmeticChange();

        float MinLeft = FLT_MAX, MaxRight = -FLT_MAX, MinTop = FLT_MAX, MaxBottom = -FLT_MAX;
        float SumCenterX = 0.0f, SumCenterY = 0.0f, SumWidth = 0.0f, SumHeight = 0.0f;
        for (const FEntry& Entry : Entries)
        {
            MinLeft    = Math::Min(MinLeft,   Entry.Pos.x);
            MaxRight   = Math::Max(MaxRight,  Entry.Pos.x + Entry.Size.x);
            MinTop     = Math::Min(MinTop,    Entry.Pos.y);
            MaxBottom  = Math::Max(MaxBottom, Entry.Pos.y + Entry.Size.y);
            SumCenterX += Entry.Pos.x + Entry.Size.x * 0.5f;
            SumCenterY += Entry.Pos.y + Entry.Size.y * 0.5f;
            SumWidth   += Entry.Size.x;
            SumHeight  += Entry.Size.y;
        }

        const float CenterX = SumCenterX / (float)Count;
        const float CenterY = SumCenterY / (float)Count;

        // Distribute walks in screen order, or nodes get shuffled into whatever order they were clicked.
        if (bDistributeX || bDistributeY)
        {
            Algo::Sort(Entries, [bDistributeX](const FEntry& A, const FEntry& B)
            {
                return bDistributeX ? (A.Pos.x < B.Pos.x) : (A.Pos.y < B.Pos.y);
            });

            const float Span   = bDistributeX ? (MaxRight - MinLeft) : (MaxBottom - MinTop);
            const float Used   = bDistributeX ? SumWidth : SumHeight;
            const float Gap    = (Span - Used) / (float)(Count - 1);
            float       Cursor = bDistributeX ? MinLeft : MinTop;

            for (FEntry& Entry : Entries)
            {
                if (bDistributeX)
                {
                    Entry.Pos.x = Cursor;
                    Cursor += Entry.Size.x + Gap;
                }
                else
                {
                    Entry.Pos.y = Cursor;
                    Cursor += Entry.Size.y + Gap;
                }
                Entry.Node->SetGridPos(Entry.Pos.x, Entry.Pos.y);
            }
            return;
        }

        for (FEntry& Entry : Entries)
        {
            switch (Alignment)
            {
                case ENodeAlignment::Left:    Entry.Pos.x = MinLeft;                              break;
                case ENodeAlignment::Right:   Entry.Pos.x = MaxRight - Entry.Size.x;              break;
                case ENodeAlignment::Top:     Entry.Pos.y = MinTop;                               break;
                case ENodeAlignment::Bottom:  Entry.Pos.y = MaxBottom - Entry.Size.y;             break;
                case ENodeAlignment::CenterX: Entry.Pos.x = CenterX - Entry.Size.x * 0.5f;        break;
                case ENodeAlignment::CenterY: Entry.Pos.y = CenterY - Entry.Size.y * 0.5f;        break;
                default: return;
            }
            Entry.Node->SetGridPos(Entry.Pos.x, Entry.Pos.y);
        }
    }

    void CEdNodeGraph::SelectDeadNodes()
    {
        TVector<CEdGraphNode*> Dead;
        CollectDeadNodes(Dead);

        Editor.ClearSelection();
        for (CEdGraphNode* Node : Dead)
        {
            Editor.SelectNode(Node->GetNodeID(), true);
        }
    }

    void CEdNodeGraph::DeleteDeadNodes()
    {
        TVector<CEdGraphNode*> Dead;
        CollectDeadNodes(Dead);
        if (!Dead.IsEmpty())
        {
            SetPendingEditLabel("Delete Unused Nodes");
            RemoveNodes(Dead);
        }
    }

    void CEdNodeGraph::TidyGraph()
    {
        // Column spacing is generous since cramped columns make long wires ambiguous.
        constexpr float kColumnGap = 90.0f;
        constexpr float kRowGap    = 28.0f;
        constexpr float kBlockGap  = 90.0f;

        THashSet<CEdGraphNode*> Contributing;
        CollectContributingNodes(Contributing);

        // Whatever reaches no root is laid out by its own wires as a second block, so unfinished work keeps its shape.
        THashSet<CEdGraphNode*> Unrooted;
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (!Node->IsCommentNode() && !Contributing.Contains(Node.Get()))
            {
                Unrooted.Add(Node.Get());
            }
        }
        if (Contributing.IsEmpty() && Unrooted.IsEmpty())
        {
            return;
        }

        SetPendingEditLabel("Arrange Nodes");
        NotifyCosmeticChange();

        THashMap<CEdGraphNode*, float> PlacedY;

        // Columns run right to left from the consumers, and the block's bottom edge is returned.
        auto LayoutBlock = [&](const THashSet<CEdGraphNode*>& Block, float RightEdge, float Top)
        {
            TVector<CEdGraphNode*> Sorted;
            GraphAlgorithms::TopologicalSortReachable(Nodes, Block, Sorted);

            // Longest path, not shortest, so no wire skips backwards over a column.
            THashMap<CEdGraphNode*, int32> Depth;
            for (CEdGraphNode* Node : Block)
            {
                Depth[Node] = 0;
            }

            // Walking Sorted backwards visits every consumer before its producers, as the relaxation needs.
            int32 MaxDepth = 0;
            for (int32 i = Sorted.Num() - 1; i >= 0; --i)
            {
                CEdGraphNode* Node = Sorted[i];
                for (const auto& InputPinRef : Node->GetInputPins())
                {
                    for (CEdNodeGraphPin* Connected : InputPinRef->GetConnections())
                    {
                        CEdGraphNode* Producer = Connected->GetOwningNode();
                        if (Block.Contains(Producer))
                        {
                            Depth[Producer] = Math::Max(Depth[Producer], Depth[Node] + 1);
                            MaxDepth = Math::Max(MaxDepth, Depth[Producer]);
                        }
                    }
                }
            }

            // Filled in the graph's node order, since the map's pointer keys would reorder a column every launch.
            TVector<TVector<CEdGraphNode*>> Columns;
            Columns.SetNum(MaxDepth + 1);
            for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
            {
                if (const int32* NodeDepth = Depth.Find(Node.Get()))
                {
                    Columns[*NodeDepth].Add(Node.Get());
                }
            }

            float Bottom = Top;
            float ColumnRight = RightEdge;
            for (TVector<CEdGraphNode*>& Column : Columns)
            {
                // A single barycentric pass against the consumers already placed, which removes the obvious tangles.
                auto Barycenter = [&](CEdGraphNode* Node)
                {
                    float Sum = 0.0f;
                    int32 Count = 0;
                    for (const auto& OutputPinRef : Node->GetOutputPins())
                    {
                        for (CEdNodeGraphPin* Connected : OutputPinRef->GetConnections())
                        {
                            if (const float* Placed = PlacedY.Find(Connected->GetOwningNode()))
                            {
                                // The pin's row breaks the tie between two producers of one consumer, so their wires do not cross.
                                const auto& ConsumerInputs = Connected->GetOwningNode()->GetInputPins();
                                Sum += *Placed + (float)(Algo::FindIf(ConsumerInputs, [Connected](const auto& Pin) { return Pin.Get() == Connected; }) - ConsumerInputs.begin());
                                ++Count;
                            }
                        }
                    }
                    return Count > 0 ? (Sum / (float)Count) : FLT_MAX;
                };
                Algo::StableSort(Column, [&](CEdGraphNode* A, CEdGraphNode* B) { return Barycenter(A) < Barycenter(B); });

                float WidestInColumn = 0.0f;
                for (CEdGraphNode* Node : Column)
                {
                    WidestInColumn = Math::Max(WidestInColumn, Editor.GetNodeSize(Node->GetNodeID()).x);
                }

                const float ColumnX = ColumnRight - WidestInColumn;
                float CursorY = Top;
                for (CEdGraphNode* Node : Column)
                {
                    Node->SetGridPos(ColumnX, CursorY);
                    PlacedY[Node] = CursorY;
                    CursorY += Editor.GetNodeSize(Node->GetNodeID()).y + kRowGap;
                }

                Bottom = Math::Max(Bottom, CursorY);
                ColumnRight = ColumnX - kColumnGap;
            }
            return Bottom;
        };

        // The first consumer keeps its place, and everything else is arranged around it.
        auto IsAnchor = [&](const TStrongObjectPtr<CEdGraphNode>& Node)
        {
            return Contributing.IsEmpty() ? Unrooted.Contains(Node.Get()) : IsGraphRootNode(Node.Get());
        };
        const CEdGraphNode* Anchor = Algo::FindIf(Nodes, IsAnchor)->Get();
        const float RightEdge = Anchor->GetNodeX() + Editor.GetNodeSize(Anchor->GetNodeID()).x;

        float Top = Anchor->GetNodeY();
        if (!Contributing.IsEmpty())
        {
            Top = LayoutBlock(Contributing, RightEdge, Top) + kBlockGap;
        }
        if (!Unrooted.IsEmpty())
        {
            LayoutBlock(Unrooted, RightEdge, Top);
        }
    }

    void CEdNodeGraph::DrawAlignmentMenuItems()
    {
        struct FAlignEntry { ENodeAlignment Mode; const char* Label; const char* Shortcut; };

        static constexpr FAlignEntry Entries[] =
        {
            { ENodeAlignment::Left,        "Align Left",      "Shift+A" },
            { ENodeAlignment::Right,       "Align Right",     "Shift+D" },
            { ENodeAlignment::Top,         "Align Top",       "Shift+W" },
            { ENodeAlignment::Bottom,      "Align Bottom",    "Shift+S" },
            { ENodeAlignment::CenterX,     "Align Center X",  "Shift+X" },
            { ENodeAlignment::CenterY,     "Align Center Y",  "Shift+Y" },
            { ENodeAlignment::DistributeX, "Distribute X",    nullptr   },
            { ENodeAlignment::DistributeY, "Distribute Y",    nullptr   },
        };

        // Graying the whole set out beats offering items that silently do nothing.
        const bool bEnabled = Editor.GetSelectedNodeCount() >= 2;

        for (const FAlignEntry& Entry : Entries)
        {
            if (Entry.Mode == ENodeAlignment::DistributeX)
            {
                ImGui::Separator();
            }
            if (ImGui::MenuItem(Entry.Label, Entry.Shortcut, false, bEnabled))
            {
                AlignSelectedNodes(Entry.Mode);
            }
        }
    }

    void CEdNodeGraph::StraightenSelection()
    {
        TVector<int64> Targets = Editor.GetSelectedNodes();
        if (Targets.IsEmpty() && Editor.GetHoveredNode() != 0)
        {
            Targets.Add(Editor.GetHoveredNode());
        }

        bool bMoved = false;
        for (int64 NodeID : Targets)
        {
            CEdGraphNode* Node = FindNode(NodeID);
            if (Node == nullptr || Node->IsCommentNode())
            {
                continue;
            }

            // The first wire in is the one a reader follows, and a node fed by nothing lines up with what it feeds.
            CEdNodeGraphPin* Pin = nullptr;
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Input : Node->GetInputPins())
            {
                if (Input->HasConnection())
                {
                    Pin = Input.Get();
                    break;
                }
            }
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Output : Node->GetOutputPins())
            {
                if (Pin == nullptr && Output->HasConnection())
                {
                    Pin = Output.Get();
                }
            }

            ImVec2 PinAnchor;
            ImVec2 FarAnchor;
            if (Pin == nullptr || !Editor.GetPinAnchor(Pin->GetPinGUID(), PinAnchor) || !Editor.GetPinAnchor(Pin->GetConnection(0)->GetPinGUID(), FarAnchor))
            {
                continue;
            }

            if (!bMoved)
            {
                SetPendingEditLabel("Straighten Wires");
                NotifyCosmeticChange();
                bMoved = true;
            }
            Node->SetGridPos(Node->GetNodeX(), Node->GetNodeY() + FarAnchor.y - PinAnchor.y);
        }
    }
}
