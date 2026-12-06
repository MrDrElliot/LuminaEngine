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
    static constexpr uint32 GNodeErrorHeaderColor   = IM_COL32(200, 45, 45, 255);
    static constexpr uint32 GNodeWarningHeaderColor = IM_COL32(205, 155, 35, 255);
    static constexpr uint32 GNodeErrorPinColor      = IM_COL32(255, 70, 70, 255);
    static constexpr uint32 GNodeErrorBubbleColor   = IM_COL32(58, 18, 18, 240);
    static constexpr uint32 GNodeWarningBubbleColor = IM_COL32(54, 42, 14, 240);
    static constexpr uint32 GNodeErrorTextColor     = IM_COL32(255, 220, 220, 255);

    void CEdNodeGraph::DrawPinDebugValue(CEdNodeGraphPin* Pin)
    {
        if (!DebugContext.bEnabled || DebugContext.PinValues == nullptr || Pin == nullptr)
        {
            return;
        }

        auto It = DebugContext.PinValues->Find(Pin);
        if (It == nullptr)
        {
            return;
        }

        ImGui::Spring(0);
        ImGui::TextColored(ImVec4(0.45f, 0.9f, 1.0f, 1.0f), "%s", *(*It));
    }

    void CEdNodeGraph::DrawRerouteNode(CEdGraphNode* Node)
    {
        // The knot itself moves the node, and a lobe either side of it takes or gives a wire.
        constexpr float LobeReach = NodeGraphPrivate::kRerouteKnotRadius * 2.5f;

        CEdNodeGraphPin* InputPin  = Node->GetInputPins().IsEmpty() ? nullptr : Node->GetInputPins()[0].Get();
        CEdNodeGraphPin* OutputPin = Node->GetOutputPins().IsEmpty() ? nullptr : Node->GetOutputPins()[0].Get();
        const ImU32 Color = OutputPin != nullptr ? GetWireColor(OutputPin) : IM_COL32_WHITE;

        FGraphNodeStyle Style;
        Style.Padding             = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        Style.Rounding            = NodeGraphPrivate::kRerouteKnotRadius;
        Style.BorderWidth         = 0.0f;
        Style.HoveredBorderWidth  = 1.5f;
        Style.SelectedBorderWidth = 2.0f;
        Style.Background          = 0;

        BeginCanvasNode(Node, Style);
        const ImVec2 Min = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(NodeGraphPrivate::kRerouteKnotRadius * 2.0f, NodeGraphPrivate::kRerouteKnotRadius * 2.0f));
        const ImVec2 Center = Min + ImVec2(NodeGraphPrivate::kRerouteKnotRadius, NodeGraphPrivate::kRerouteKnotRadius);

        if (InputPin != nullptr)
        {
            Editor.Pin(InputPin->GetPinGUID(), EGraphPinKind::Input, Color,
                ImRect(ImVec2(Center.x - LobeReach, Center.y - NodeGraphPrivate::kRerouteKnotRadius), ImVec2(Center.x - NodeGraphPrivate::kRerouteKnotRadius * 0.6f, Center.y + NodeGraphPrivate::kRerouteKnotRadius)), Center);
        }
        if (OutputPin != nullptr)
        {
            Editor.Pin(OutputPin->GetPinGUID(), EGraphPinKind::Output, Color,
                ImRect(ImVec2(Center.x + NodeGraphPrivate::kRerouteKnotRadius * 0.6f, Center.y - NodeGraphPrivate::kRerouteKnotRadius), ImVec2(Center.x + LobeReach, Center.y + NodeGraphPrivate::kRerouteKnotRadius)), Center);
        }
        Editor.EndNode();

        if (ImDrawList* DrawList = Editor.GetNodeBackgroundDrawList(Node->GetNodeID()))
        {
            DrawList->AddCircleFilled(Center, NodeGraphPrivate::kRerouteKnotRadius + 1.5f, ImGui::GetColorU32(IM_COL32(0, 0, 0, 180)), 16);
            DrawList->AddCircleFilled(Center, NodeGraphPrivate::kRerouteKnotRadius, ImGui::GetColorU32(Color), 16);
            DrawList->AddCircleFilled(Center, NodeGraphPrivate::kRerouteKnotRadius * 0.4f, ImGui::GetColorU32(IM_COL32(0, 0, 0, 110)), 12);
        }
    }

    void CEdNodeGraph::DrawNodeDiagnostics(const CEdGraphNode* Node)
    {
        constexpr float kGap      = 8.0f;
        constexpr float kPadding  = 8.0f;
        constexpr float kMinWidth = 260.0f;
        constexpr float kRounding = 6.0f;
        constexpr float kArrowX   = 18.0f;

        struct FLine
        {
            FString Title;
            FString Body;
            ImU32   TitleColor;
            float   TitleHeight;
            float   BodyHeight;
        };

        const int64 NodeID = Node->GetNodeID();

        // Errors always show, while warnings wait for the pointer or a selection so a busy graph stays readable.
        const bool bShowWarnings = Editor.GetHoveredNode() == NodeID || Editor.IsNodeSelected(NodeID);
        if (!Node->HasError() && !(bShowWarnings && Node->HasWarning()))
        {
            return;
        }

        ImDrawList* DrawList = Editor.GetNodeBackgroundDrawList(NodeID);
        if (DrawList == nullptr)
        {
            return;
        }

        const ImVec2 Position(Node->GetNodeX(), Node->GetNodeY());
        const ImVec2 NodeSize = Editor.GetNodeSize(NodeID);

        ImFont*     Font      = ImGui::GetFont();
        const float FontSize  = ImGui::GetFontSize();
        const float Width     = Math::Max(NodeSize.x, kMinWidth);
        const float WrapWidth = Width - kPadding * 2.0f;

        TVector<FLine> Lines;
        float Height = kPadding;
        auto Append = [&](const TVector<EdNodeGraph::FError>& Diagnostics, const char* Icon, ImU32 TitleColor)
        {
            for (const EdNodeGraph::FError& Diagnostic : Diagnostics)
            {
                FLine Line{ FString(Icon) + " " + Diagnostic.Name, Diagnostic.Description, TitleColor };
                Line.TitleHeight = Font->CalcTextSizeA(FontSize, FLT_MAX, WrapWidth, *Line.Title).y;
                Line.BodyHeight  = Line.Body.IsEmpty() ? 0.0f : Font->CalcTextSizeA(FontSize, FLT_MAX, WrapWidth, *Line.Body).y + kPadding * 0.5f;
                Height += Line.TitleHeight + Line.BodyHeight + kPadding;
                Lines.Add(Move(Line));
            }
        };
        Append(Node->GetErrors(), LE_ICON_EXCLAMATION_THICK, GNodeErrorPinColor);
        if (bShowWarnings)
        {
            Append(Node->GetWarnings(), LE_ICON_ALERT, GNodeWarningHeaderColor);
        }

        const ImU32  Accent = Node->HasError() ? GNodeErrorHeaderColor : GNodeWarningHeaderColor;
        const ImVec2 Min(Position.x, Position.y + NodeSize.y + kGap);
        const ImVec2 Max(Min.x + Width, Min.y + Height);

        DrawList->AddTriangleFilled(ImVec2(Min.x + kArrowX, Min.y), ImVec2(Min.x + kArrowX + kGap, Min.y - kGap), ImVec2(Min.x + kArrowX + kGap * 2.0f, Min.y), Accent);
        DrawList->AddRectFilled(Min, Max, Node->HasError() ? GNodeErrorBubbleColor : GNodeWarningBubbleColor, kRounding);
        DrawList->AddRect(Min, Max, Accent, kRounding, 1.5f);

        ImVec2 TextPos = Min + ImVec2(kPadding, kPadding);
        for (const FLine& Line : Lines)
        {
            DrawList->AddText(Font, FontSize, TextPos, Line.TitleColor, *Line.Title, nullptr, WrapWidth);
            if (!Line.Body.IsEmpty())
            {
                DrawList->AddText(Font, FontSize, TextPos + ImVec2(0.0f, Line.TitleHeight + kPadding * 0.5f), GNodeErrorTextColor, *Line.Body, nullptr, WrapWidth);
            }
            TextPos.y += Line.TitleHeight + Line.BodyHeight + kPadding;
        }
    }

    void CEdNodeGraph::PlaceNodeAtScreen(CEdGraphNode* Node, ImVec2 ScreenPos)
    {
        if (Node != nullptr)
        {
            const ImVec2 CanvasPos = Editor.ScreenToCanvas(ScreenPos);
            Node->SetGridPos(CanvasPos.x, CanvasPos.y);
        }
    }

    void CEdNodeGraph::FocusNode(CEdGraphNode* Node)
    {
        if (Node != nullptr)
        {
            Editor.SelectNode(Node->GetNodeID(), false);
            Editor.NavigateToSelection(0.25f);
        }
    }

    void CEdNodeGraph::QueueFrameNodes(const TVector<int64>& NodeIDs)
    {
        PendingFrameNodes = NodeIDs;
        bHasPendingFrame  = true;
    }

    void CEdNodeGraph::DrawPinTooltip(CEdNodeGraphPin* Pin)
    {
        const FString TypeName = Pin->IsExecutionPin() ? FString("Execution") : Pin->GetPinTypeName();
        if (!TypeName.IsEmpty())
        {
            ImGui::TextColored(ImVec4(0.60f, 0.80f, 1.00f, 1.0f), "%s", *TypeName);
            ImGui::SameLine();
        }

        ImGui::TextUnformatted(*Pin->GetPinName());

        if (!Pin->GetPinTooltip().IsEmpty())
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
            ImGui::TextDisabled("%s", *Pin->GetPinTooltip());
            ImGui::PopTextWrapPos();
        }
    }

    void CEdNodeGraph::BeginCanvasNode(CEdGraphNode* Node, const FGraphNodeStyle& Style)
    {
        ImVec2 Position(Node->GetNodeX(), Node->GetNodeY());
        Editor.BeginNode(Node->GetNodeID(), Position, Style);
        SyncNodePosition(Node, Position);
    }

    void CEdNodeGraph::SyncNodePosition(CEdGraphNode* Node, ImVec2 Position)
    {
        if (Position.x != Node->GetNodeX() || Position.y != Node->GetNodeY())
        {
            Node->SetGridPos(Position.x, Position.y);
            bLayoutChangedSinceImage = true;
        }
    }

    ImU32 CEdNodeGraph::GetWireColor(const CEdNodeGraphPin* OutputPin) const
    {
        // Followed back through reroutes to the output that makes the value, with a hop limit in case reroutes loop.
        for (int32 Hop = 0; OutputPin != nullptr && Hop < 64; ++Hop)
        {
            const CEdGraphNode* Owner = OutputPin->GetOwningNode();
            const CEdNodeGraphPin* Source = Owner != nullptr && Owner->IsRerouteNode() ? Owner->GetRerouteSourcePin() : nullptr;
            if (Source == nullptr || !Source->HasConnection())
            {
                break;
            }
            OutputPin = Source->Connections[0];
        }
        return OutputPin != nullptr ? OutputPin->GetPinColor() : IM_COL32_WHITE;
    }

    FGraphStyle CEdNodeGraph::GetGraphStyle() const
    {
        const CNodeGraphSettings* Settings = GetDefault<CNodeGraphSettings>();
        return FGraphStyle{ Settings->PinRadius, Settings->ExecutionPinRadius, Settings->WireThickness, Settings->ExecutionWireThickness };
    }

    void CEdNodeGraph::GetLinkStyle(CEdNodeGraphPin* InputPin, CEdNodeGraphPin* OutputPin, ImU32& OutColor, float& OutThickness) const
    {
        OutColor     = GetWireColor(OutputPin);
        OutThickness = OutputPin != nullptr && OutputPin->IsExecutionPin() ? Style.ExecutionWireThickness : Style.WireThickness;
    }

    void CEdNodeGraph::DrawStandardNode(CEdGraphNode* Node)
    {
        FGraphNodeBuilder NodeBuilder(Editor);

        ImVec2 Position(Node->GetNodeX(), Node->GetNodeY());
        NodeBuilder.Begin(Node->GetNodeID(), Position);
        SyncNodePosition(Node, Position);

        if (!Node->WantsTitlebar())
        {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        }

        const bool bNodeActive = DebugContext.bEnabled && DebugContext.ActiveNodes != nullptr
            && DebugContext.ActiveNodes->Contains(Node);
        uint32 HeaderColor = bNodeActive ? IM_COL32(235, 170, 40, 255) : Node->GetNodeTitleColor();
        if (Node->HasError())
        {
            HeaderColor = GNodeErrorHeaderColor;
        }
        else if (Node->HasWarning())
        {
            HeaderColor = GNodeWarningHeaderColor;
        }
        NodeBuilder.Header(HeaderColor, Node->WantsTitlebar());

        if (!Node->WantsTitlebar())
        {
            ImGui::PopStyleVar();
        }

        ImGui::Spring(0);
        Node->DrawNodeTitleBar();

        if (bDebug)
        {
            ImGui::Text("(ID - %lld)", (long long)Node->GetNodeID());
        }

        ImGui::Spring(1);
        ImGui::Dummy(ImVec2(0.0f, Node->WantsTitlebar() ? FGraphNodeStyle::RowHeight() : 0.0f));
        ImGui::Spring(0);
        NodeBuilder.EndHeader();

        if (Node->GetInputPins().IsEmpty())
        {
            ImGui::BeginVertical("inputs", ImVec2(0, 0), 0.0f);
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::EndVertical();
        }

        const ImVec4 DisabledText(0.5f, 0.5f, 0.5f, 0.6f);

        for (const auto& InputPinRef : Node->GetInputPins())
        {
            CEdNodeGraphPin* InputPin = InputPinRef.Get();
            ImU32 PinColor = InputPin->HasConnection() ? GetWireColor(InputPin->GetConnection(0)) : InputPin->GetPinColor();
            PinColor = Node->HasError() ? GNodeErrorPinColor : PinColor;
            const bool  bDisabled = InputPin->IsDisabled();

            NodeBuilder.Input(InputPin->GetPinGUID(), PinColor);
            ImGui::PushID(InputPin);
            if (bDisabled)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, DisabledText);
            }

            FGraphNodeBuilder::PinIcon(MakePinIcon(InputPin, PinColor, bDisabled));
            ImGui::Spring(0);
            ImGui::TextUnformatted(*InputPin->GetPinName());

            // Inline editors for unconnected pins, opt-in per graph through ShouldDrawInlinePinEditors().
            if (ShouldDrawInlinePinEditors() && !InputPin->HasConnection() && InputPin->HasInlineEditor())
            {
                ImGui::Spring(1.0f, 12.0f);
                InputPin->DrawPin();
            }

            DrawPinDebugValue(InputPin);
            if (bDebug)
            {
                ImGui::Text("(ID - %i)", InputPin->GetPinGUID());
            }
            ImGui::Spring(0);

            if (bDisabled)
            {
                ImGui::PopStyleColor();
            }
            ImGui::PopID();
            NodeBuilder.EndInput();
        }

        NodeBuilder.Middle();
        Node->DrawNodeBody();

        for (const auto& OutputPinRef : Node->GetOutputPins())
        {
            CEdNodeGraphPin* OutputPin = OutputPinRef.Get();
            const ImU32 PinColor  = Node->HasError() ? GNodeErrorPinColor : OutputPin->GetPinColor();
            const bool  bDisabled = OutputPin->IsDisabled();

            NodeBuilder.Output(OutputPin->GetPinGUID(), PinColor);
            ImGui::PushID(OutputPin);
            ImGui::Spring(0);
            if (bDisabled)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, DisabledText);
            }

            ImGui::Spring(1, 1);
            DrawPinDebugValue(OutputPin);
            ImGui::TextUnformatted(*OutputPin->GetPinName());
            ImGui::Spring(0);
            FGraphNodeBuilder::PinIcon(MakePinIcon(OutputPin, PinColor, bDisabled));

            if (bDebug)
            {
                ImGui::Text("(ID - %i)", OutputPin->GetPinGUID());
            }
            if (bDisabled)
            {
                ImGui::PopStyleColor();
            }
            ImGui::PopID();
            NodeBuilder.EndOutput();
        }

        DrawNodePreview(Node, NodeBuilder);
        NodeBuilder.End();

        float   Heat = 0.0f;
        FString HeatLabel;
        if (GetNodeHeat(Node, Heat, HeatLabel))
        {
            DrawNodeHeat(Node, Heat, HeatLabel);
        }

        FString Badge;
        ImU32   BadgeColor = 0;
        if (GetNodeBadge(Node, Badge, BadgeColor))
        {
            DrawNodeBadge(Node, Badge, BadgeColor);
        }

        if (IsNodePreviewed(Node))
        {
            constexpr float Radius = 11.0f;
            const ImVec2 Corner(Node->GetNodeX() + Editor.GetNodeSize(Node->GetNodeID()).x, Node->GetNodeY());
            ImDrawList* DrawList = Editor.GetNodeBackgroundDrawList(Node->GetNodeID());
            DrawList->AddCircleFilled(Corner, Radius, EditorColors::U32(EditorColors::Accent()));
            DrawList->AddText(ImGuiX::CenteredIconPos(LE_ICON_EYE, Corner - ImVec2(Radius, Radius), Corner + ImVec2(Radius, Radius)), IM_COL32_WHITE, LE_ICON_EYE);
        }

        DrawNodeDiagnostics(Node);
    }

    void CEdNodeGraph::DrawNodePreview(CEdGraphNode* Node, FGraphNodeBuilder& Builder)
    {
        if (!HasNodePreview(Node))
        {
            return;
        }

        Builder.Footer();
        if (Node->bShowPreview)
        {
            // A full-width row of its own, since the node's vertical layout re-aligns a narrower item by moving vertices it drew.
            ImGui::BeginHorizontal("Preview");
            ImGui::Spring(1.0f, 0.0f);
            DrawNodePreviewContent(Node);
            ImGui::Spring(1.0f, 0.0f);
            ImGui::EndHorizontal();
        }

        if (Builder.ExpandToggle(Node->bShowPreview))
        {
            SetPendingEditLabel(Node->bShowPreview ? FName("Hide Node Preview") : FName("Show Node Preview"));
            Node->bShowPreview = !Node->bShowPreview;
            NotifyCosmeticChange();
        }
    }

    void CEdNodeGraph::DrawGraph()
    {
        LUMINA_PROFILE_SCOPE();

        TVector<TPair<CEdNodeGraphPin*, CEdNodeGraphPin*>> Links;
        CollectLinks(Links);

        // The view is not saved with the asset, so the content is framed once every node has been measured.
        if (bNeedsInitialFraming && Editor.HasDrawn())
        {
            bNeedsInitialFraming = false;
            Editor.NavigateToContent(0.0f);
        }

        if (bHasPendingFrame)
        {
            bHasPendingFrame = false;
            if (!PendingFrameNodes.IsEmpty())
            {
                Editor.ClearSelection();
            }

            ImRect Bounds(ImVec2(FLT_MAX, FLT_MAX), ImVec2(-FLT_MAX, -FLT_MAX));
            for (const auto& NodeRef : Nodes)
            {
                const int64 FrameID = NodeRef->GetNodeID();
                if (!PendingFrameNodes.IsEmpty())
                {
                    if (Algo::Find(PendingFrameNodes, FrameID) == PendingFrameNodes.end())
                    {
                        continue;
                    }
                    Editor.SelectNode(FrameID, true);
                }
                Bounds.Add(GetNodeBounds(NodeRef.Get()));
            }

            // Instant rather than animated, so a caller reading the view back next frame sees where it landed.
            if (Bounds.Min.x <= Bounds.Max.x)
            {
                Bounds.Expand(60.0f);
                Editor.NavigateTo(Bounds, 0.0f);
            }
            PendingFrameNodes.Reset();
        }

        Style = GetGraphStyle();
        Editor.Begin(*GetName(), Nodes.Num());

        const FGraphLinkDrag* PinDrag = Editor.GetLinkDrag();
        DragSourcePin   = PinDrag != nullptr ? FindPinByGUID(PinDrag->FromPin) : nullptr;
        bDragMovesLinks = PinDrag != nullptr && PinDrag->bMoveLinks;

        // Skipped when the graph declares no root, which keeps it off graphs with no dead-node notion.
        THashSet<CEdGraphNode*> ContributingNodes;
        if (bFadeDeadNodes)
        {
            CollectContributingNodes(ContributingNodes);
        }

        DrawGraphOverlay(Links);

        // Larger comments go first, so one nested inside another draws over it.
        TVector<CEdNode_Comment*> Comments;
        for (const auto& NodeRef : Nodes)
        {
            if (NodeRef->IsCommentNode())
            {
                Comments.Add(static_cast<CEdNode_Comment*>(NodeRef.Get()));
            }
        }
        Algo::StableSort(Comments, [](const CEdNode_Comment* A, const CEdNode_Comment* B) { return A->Width * A->Height > B->Width * B->Height; });
        for (CEdNode_Comment* Comment : Comments)
        {
            DrawCommentNode(Comment);
        }

        for (const auto& NodeRef : Nodes)
        {
            CEdGraphNode* Node = NodeRef.Get();
            if (Node->IsCommentNode())
            {
                continue;
            }

            // This node reaches no output, so the compiler never emits it, and it costs nothing when connected.
            const bool bDeadNode = (!ContributingNodes.IsEmpty() && !ContributingNodes.Contains(Node)) || IsNodeIdle(Node);
            if (bDeadNode)
            {
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
            }

            if (Node->WantsRerouteDotRendering())
            {
                DrawRerouteNode(Node);
            }
            else if (!DrawCustomNode(Node))
            {
                DrawStandardNode(Node);
            }

            if (bDeadNode)
            {
                ImGui::PopStyleVar();
            }
        }

        const bool bFlowLinks = DebugContext.bEnabled && DebugContext.bFlowLinks;
        for (const auto& [InputPin, OutputPin] : Links)
        {
            ImU32 Color     = IM_COL32_WHITE;
            float Thickness = Style.WireThickness;
            GetLinkStyle(InputPin, OutputPin, Color, Thickness);
            Editor.Link(MakeLinkID(InputPin, OutputPin), OutputPin->GetPinGUID(), InputPin->GetPinGUID(), Color, Thickness,
                bFlowLinks || WantsLinkFlow(InputPin, OutputPin));

            FString Badge;
            ImU32   BadgeColor = 0;
            if (GetLinkBadge(InputPin, OutputPin, Badge, BadgeColor))
            {
                Editor.LinkBadge(Badge, BadgeColor);
            }
        }
        SubmitZipTies();

        Editor.End();

        DrawCommentHints();

        // A request that rewired or deleted leaves the collected pairs naming pins that may be gone.
        const uint64 VersionBeforeRequests = ContentVersion;
        HandleCanvasRequests(Links);
        if (ContentVersion != VersionBeforeRequests)
        {
            CollectLinks(Links);
        }
        DrawCanvasPopups(Links);

        // Reporting none lets consumers fall back rather than picking an arbitrary selection member.
        if (NodeSelectedCallback)
        {
            NodeSelectedCallback(Editor.GetSelectedNodeCount() == 1 ? FindNode(Editor.GetSelectedNodes()[0]) : nullptr);
        }

        if (LinkSelectedCallback)
        {
            const TVector<uint64> SelectedLinks = Editor.GetSelectedLinks();
            const TPair<CEdNodeGraphPin*, CEdNodeGraphPin*>* Selected = SelectedLinks.IsEmpty() ? nullptr : NodeGraphPrivate::FindLink(Links, SelectedLinks[0]);
            LinkSelectedCallback(Selected != nullptr ? Selected->Key : nullptr, Selected != nullptr ? Selected->Value : nullptr);
        }

        Editor.EndWindow();

        // The host window is current again, and a spawned node is placed under the cursor.
        DrawCanvasDropTarget();

        // The first draw measures every node, which is opening the asset, not an edit.
        if (bFirstDraw)
        {
            RebaseUndoImage();
        }
        else
        {
            CommitFrameEdits();
        }

        bFirstDraw = false;
    }

    EGraphPinHighlight CEdNodeGraph::GetPinDragHighlight(CEdNodeGraphPin* Pin) const
    {
        if (DragSourcePin == nullptr || Pin == DragSourcePin)
        {
            return EGraphPinHighlight::None;
        }

        // Moved wires land on a pin facing the same way as the one they leave.
        if (bDragMovesLinks)
        {
            const bool bCompatible = Pin->bInputPin == DragSourcePin->bInputPin
                && Pin->IsExecutionPin() == DragSourcePin->IsExecutionPin() && !Pin->IsDisabled();
            return bCompatible ? EGraphPinHighlight::Accepts : EGraphPinHighlight::Refuses;
        }

        if (Pin->bInputPin == DragSourcePin->bInputPin || Pin->IsDisabled() || Pin->GetOwningNode() == DragSourcePin->GetOwningNode())
        {
            return EGraphPinHighlight::Refuses;
        }

        CEdNodeGraphPin* Output = Pin->bInputPin ? DragSourcePin : Pin;
        CEdNodeGraphPin* Input  = Pin->bInputPin ? Pin : DragSourcePin;
        return GetSchema().CanCreateConnection(Output, Input) ? EGraphPinHighlight::Accepts : EGraphPinHighlight::Refuses;
    }

    FGraphPinIcon CEdNodeGraph::MakePinIcon(CEdNodeGraphPin* Pin, ImU32 Color, bool bDisabled) const
    {
        const ImU32 Alpha = bDisabled ? 80 : 255;

        FGraphPinIcon Icon;
        Icon.Color      = (Color & ~IM_COL32_A_MASK) | (Alpha << IM_COL32_A_SHIFT);
        Icon.InnerColor = IM_COL32(32, 32, 32, Alpha);
        Icon.Shape      = Pin->GetPinShape();
        Icon.Radius     = Icon.Shape == EGraphPinShape::Execution ? Style.ExecutionPinRadius : Style.PinRadius;
        Icon.Highlight  = GetPinDragHighlight(Pin);
        Icon.bConnected = Pin->HasConnection();
        return Icon;
    }

    void CEdNodeGraph::DrawNodeHeat(CEdGraphNode* Node, float Heat, const FString& Label)
    {
        constexpr float BarHeight = 3.0f;
        constexpr float Inset     = 6.0f;

        // Green for cheap, amber in the middle, red for the node costing the most.
        const ImVec4 Cool(0.35f, 0.80f, 0.47f, 1.0f);
        const ImVec4 Warm(0.94f, 0.75f, 0.27f, 1.0f);
        const ImVec4 Hot(0.92f, 0.33f, 0.27f, 1.0f);
        const float  Clamped = Math::Saturate(Heat);
        const ImU32  Color   = EditorColors::U32(Clamped < 0.5f ? ImLerp(Cool, Warm, Clamped * 2.0f) : ImLerp(Warm, Hot, (Clamped - 0.5f) * 2.0f));

        const ImVec2 Min(Node->GetNodeX(), Node->GetNodeY());
        const ImVec2 Size = Editor.GetNodeSize(Node->GetNodeID());
        const float  Width = Math::Max((Size.x - Inset * 2.0f) * Clamped, BarHeight);

        ImDrawList* DrawList = Editor.GetNodeBackgroundDrawList(Node->GetNodeID());
        DrawList->AddRectFilled(ImVec2(Min.x + Inset, Min.y + Size.y - BarHeight - 2.0f), ImVec2(Min.x + Inset + Width, Min.y + Size.y - 2.0f), Color, BarHeight * 0.5f);

        const ImVec2 TextSize = ImGui::CalcTextSize(*Label);
        DrawList->AddText(ImVec2(Min.x + Size.x - TextSize.x - Inset, Min.y + Inset * 0.5f), Color, *Label);
    }

    void CEdNodeGraph::DrawNodeBadge(CEdGraphNode* Node, const FString& Text, ImU32 Color)
    {
        constexpr float PadX = 6.0f;
        constexpr float PadY = 2.0f;

        // Centered on the top edge, so it reads as a tag on the node without covering its title.
        const ImVec2 Min(Node->GetNodeX(), Node->GetNodeY());
        const ImVec2 Size     = Editor.GetNodeSize(Node->GetNodeID());
        const ImVec2 TextSize = ImGui::CalcTextSize(*Text);
        const ImVec2 PillMin(Min.x + (Size.x - TextSize.x) * 0.5f - PadX, Min.y - TextSize.y * 0.5f - PadY);
        const ImVec2 PillMax(PillMin.x + TextSize.x + PadX * 2.0f, PillMin.y + TextSize.y + PadY * 2.0f);

        ImDrawList* DrawList = Editor.GetNodeBackgroundDrawList(Node->GetNodeID());
        DrawList->AddRectFilled(PillMin, PillMax, Color, (PillMax.y - PillMin.y) * 0.5f);
        DrawList->AddText(ImVec2(PillMin.x + PadX, PillMin.y + PadY), IM_COL32_WHITE, *Text);
    }

    bool CEdNodeGraph::GetVisibleCanvasRect(ImVec2& OutMin, ImVec2& OutMax, float& OutZoom) const
    {
        const ImRect Visible = Editor.GetVisibleCanvasRect();
        OutMin  = Visible.Min;
        OutMax  = Visible.Max;
        OutZoom = Editor.GetZoom();
        return Editor.HasDrawn();
    }
}
