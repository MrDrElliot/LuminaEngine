#include "RuntimePCH.h"
#include "TreeListView.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    namespace
    {
        constexpr float kRowHeight = 15.0f;

        // Room kept for the name ahead of the trailing toggles, which give way one at a time once a narrow column cannot fit it.
        constexpr float kMinNameWidthInFonts = 2.0f;

        // Falls back to the plain TooltipText when no rich fields are set.
        void DrawTreeNodeTooltip(const FTreeNodeDisplay& Display)
        {
            const bool bRich = !Display.TooltipTitle.IsEmpty() || !Display.TooltipChips.IsEmpty();
            if (!bRich)
            {
                ImGuiX::TextTooltip("{}", Display.TooltipText);
                return;
            }

            if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                return;
            }

            const float Scale = ImGuiX::GetUIScale();

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(11.0f * Scale, 9.0f * Scale));
            if (ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None))
            {
                const char* Title = Display.TooltipTitle.IsEmpty() ? *Display.DisplayName : *Display.TooltipTitle;
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.97f, 1.0f, 1.0f));
                ImGui::TextUnformatted(Title);
                ImGui::PopStyleColor();

                if (!Display.TooltipSubtitle.IsEmpty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.52f, 0.55f, 0.62f, 1.0f));
                    ImGui::TextUnformatted(*Display.TooltipSubtitle);
                    ImGui::PopStyleColor();
                }

                if (!Display.TooltipNotice.IsEmpty())
                {
                    ImGui::TextColored(EditorColors::Warning(), "%s", *Display.TooltipNotice);
                }

                if (!Display.TooltipChips.IsEmpty())
                {
                    ImGui::Dummy(ImVec2(0.0f, 3.0f * Scale));

                    if (!Display.TooltipChipHeader.IsEmpty())
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.47f, 0.53f, 1.0f));
                        ImGui::TextUnformatted(*Display.TooltipChipHeader);
                        ImGui::PopStyleColor();
                        ImGui::Dummy(ImVec2(0.0f, 2.0f * Scale));
                    }

                    ImDrawList* DL = ImGui::GetWindowDrawList();
                    const ImVec2 Origin = ImGui::GetCursorScreenPos();
                    const ImVec2 ChipPad(7.0f * Scale, 3.0f * Scale);
                    const float GapX = 5.0f * Scale;
                    const float GapY = 5.0f * Scale;
                    const float Rounding = 4.0f * Scale;
                    const float WrapWidth = 340.0f * Scale;

                    const ImU32 ChipBg     = IM_COL32(54, 57, 66, 255);
                    const ImU32 ChipBorder = IM_COL32(80, 85, 96, 255);
                    const ImU32 ChipText   = IM_COL32(206, 211, 220, 255);

                    float X = 0.0f, Y = 0.0f, LineHeight = 0.0f, MaxRight = 0.0f;
                    for (const FString& Chip : Display.TooltipChips)
                    {
                        const ImVec2 TextSize = ImGui::CalcTextSize(*Chip);
                        const float W = TextSize.x + ChipPad.x * 2.0f;
                        const float H = TextSize.y + ChipPad.y * 2.0f;

                        if (X > 0.0f && X + W > WrapWidth)
                        {
                            X = 0.0f;
                            Y += LineHeight + GapY;
                            LineHeight = 0.0f;
                        }

                        const ImVec2 P0(Origin.x + X, Origin.y + Y);
                        const ImVec2 P1(P0.x + W, P0.y + H);
                        DL->AddRectFilled(P0, P1, ChipBg, Rounding);
                        DL->AddRect(P0, P1, ChipBorder, Rounding);
                        DL->AddText(ImVec2(P0.x + ChipPad.x, P0.y + ChipPad.y), ChipText, *Chip);

                        MaxRight = ImMax(MaxRight, X + W);
                        X += W + GapX;
                        LineHeight = ImMax(LineHeight, H);
                    }

                    ImGui::Dummy(ImVec2(MaxRight, Y + LineHeight));
                }

                ImGui::EndTooltip();
            }
            ImGui::PopStyleVar();
        }
    }

    FTreeListView::~FTreeListView()
    {
        for (FNode& Node : Nodes)
        {
            if (Node.bAlive && Node.UserData != nullptr && Node.UserDataDeleter != nullptr)
            {
                Node.UserDataDeleter(Node.UserData);
                Node.UserData = nullptr;
            }
        }
    }

    void FTreeListView::Draw(const FTreeListViewContext& Context)
    {
        LUMINA_PROFILE_SCOPE();

        RebuildIfDirty(Context);
        RefreshVisibleList(Context);

        ImGuiTableFlags TableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX
        | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuterH | ImGuiTableFlags_NoBordersInBody | ImGuiTableFlags_BordersV;

        // Rows sit flush, so the height cell padding used to add moves into the node's frame padding.
        const ImGuiStyle& DrawStyle = ImGui::GetStyle();
        const ImVec2 RowFramePadding(DrawStyle.FramePadding.x, DrawStyle.FramePadding.y + 5.0f);

        ImGui::PushID(this);
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(2, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, RowFramePadding);
        if (ImGui::BeginTable("TreeViewTable", 1, TableFlags))
        {
            ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch);

            HandleKeyboard(Context);
            RefreshVisibleList(Context);

            // Consumed either way, so a filtered or collapsed-out reveal request simply lapses.
            const int32 ScrollToRow = PendingScrollNode >= 0 ? VisibleList.Find(PendingScrollNode) : Constants::kIndexNone;
            PendingScrollNode = -1;

            bDrawing = true;
            ImGuiListClipper Clipper;
            Clipper.Begin(VisibleList.Num());

            // The target row is off-screen by definition, and SetScrollHereY needs its real item rect.
            if (ScrollToRow != Constants::kIndexNone)
            {
                Clipper.IncludeItemByIndex(ScrollToRow);
            }

            // Submitted even while scrolled away, since a text field that misses a frame loses the keyboard.
            if (RenamingNode >= 0)
            {
                const int32 RenamingRow = VisibleList.Find(RenamingNode);
                if (RenamingRow != Constants::kIndexNone)
                {
                    Clipper.IncludeItemByIndex(RenamingRow);
                }
                else
                {
                    RenamingNode = -1;
                }
            }

            // A row's callbacks can reparent mid-iteration, invalidating rows, nodes and the Nodes vector.
            const uint32 VersionAtStart = StructureVersion;
            bool bStructureChanged = false;

            while (!bStructureChanged && Clipper.Step())
            {
                for (int i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                {
                    const int32 NodeIdx = VisibleList[i];
                    if (Context.PrepareRowFunction)
                    {
                        Context.PrepareRowFunction(*this, FTreeNodeID{NodeIdx});
                    }

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    DrawSingleRow(NodeIdx, Context);

                    if (i == ScrollToRow && bScrollCentersRow)
                    {
                        ImGui::SetScrollHereY(0.5f);
                    }
                    else if (i == ScrollToRow)
                    {
                        ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
                    }

                    if (StructureVersion != VersionAtStart)
                    {
                        bStructureChanged = true;
                        bVisibleListDirty = true;
                        break;
                    }
                }
            }

            if (bStructureChanged)
            {
                Clipper.End();
            }
            bDrawing = false;

            ImGui::EndTable();
        }

        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered())
        {
            ClearSelections(Context);
        }

        ImGui::PopStyleVar(2);
        ImGui::PopID();
    }

    void FTreeListView::RebuildIfDirty(const FTreeListViewContext& Context)
    {
        if (bDirty)
        {
            RebuildTreeNow(Context);
        }
    }

    void FTreeListView::ClearTree()
    {
        GatherExpandedHashes();

        for (FNode& Node : Nodes)
        {
            if (Node.bAlive && Node.UserData != nullptr && Node.UserDataDeleter != nullptr)
            {
                Node.UserDataDeleter(Node.UserData);
            }
        }
        Nodes.Reset();
        FreeList.Reset();
        Roots.Reset();
        VisibleList.Reset();
        SelectionAnchor = -1;
        SelectionCursor = -1;
        RenamingNode = -1;
        AliveCount = 0;
        bVisibleListDirty = true;
        ++StructureVersion;
    }

    void FTreeListView::RebuildTreeNow(const FTreeListViewContext& Context)
    {
        DEBUG_ASSERT(Context.RebuildTreeFunction);
        DEBUG_ASSERT(bDirty);

        // A rebuild is not user intent, so nothing is reported as deselected.
        ClearTree();

        // Cleared first, so a refresh requested while the tree rebuilds runs again next frame.
        bDirty = false;
        Context.RebuildTreeFunction(*this);
        bVisibleListDirty = true;
    }

    const THashSet<uint64>& FTreeListView::GatherExpandedHashes()
    {
        // Two passes, since rows labeled alike share a hash and any open one keeps it.
        for (const FNode& Node : Nodes)
        {
            if (Node.bAlive)
            {
                ExpandedHashes.Remove(Node.Hash);
            }
        }
        for (const FNode& Node : Nodes)
        {
            if (Node.bAlive && Node.State.bExpanded)
            {
                ExpandedHashes.Add(Node.Hash);
            }
        }
        return ExpandedHashes;
    }

    void FTreeListView::RefreshVisibleList(const FTreeListViewContext& Context)
    {
        const bool bWantsFilter = Context.FilterFunction && Context.bFilterActive;
        const bool bFilterMoved = bWantsFilter && (Context.FilterVersion == 0 || Context.FilterVersion != AppliedFilterVersion);
        if (bDrawing || (!bVisibleListDirty && !bFilterMoved && bWantsFilter == bFiltered))
        {
            return;
        }

        LUMINA_PROFILE_SCOPE();

        if (bFiltered && !bWantsFilter)
        {
            for (FNode& Node : Nodes)
            {
                Node.bFilterToggled = false;
            }
        }
        bFiltered = bWantsFilter;
        AppliedFilterVersion = Context.FilterVersion;
        if (bFiltered)
        {
            MarkFilterMatches(Context);
        }

        VisibleList.Reset();
        VisibleList.Reserve(AliveCount);

        // By index, since building a row's children can grow the node pool.
        for (int32 i = 0; i < Roots.Num(); ++i)
        {
            AppendVisibleSubtree(Roots[i], Context, false);
        }

        bVisibleListDirty = false;
    }

    void FTreeListView::MarkFilterMatches(const FTreeListViewContext& Context)
    {
        for (FNode& Node : Nodes)
        {
            Node.bFilterMatch = false;
            Node.bMatchBelow = false;
        }

        for (int32 Idx = 0; Idx < Nodes.Num(); ++Idx)
        {
            if (!Nodes[Idx].bAlive || !Context.FilterFunction(*this, FTreeNodeID{Idx}))
            {
                continue;
            }

            Nodes[Idx].bFilterMatch = true;
            for (int32 Above = Nodes[Idx].ParentIdx; Above >= 0 && !Nodes[Above].bMatchBelow; Above = Nodes[Above].ParentIdx)
            {
                Nodes[Above].bMatchBelow = true;
            }
        }
    }

    void FTreeListView::AppendVisibleSubtree(int32 NodeIdx, const FTreeListViewContext& Context, bool bShowUnmatched)
    {
        if (bFiltered && !bShowUnmatched && !Nodes[NodeIdx].bFilterMatch && !Nodes[NodeIdx].bMatchBelow)
        {
            return;
        }

        VisibleList.Add(NodeIdx);
        if (Nodes[NodeIdx].ParentIdx >= 0)
        {
            Nodes[Nodes[NodeIdx].ParentIdx].LastShownChild = NodeIdx;
        }
        if (!IsNodeOpen(Nodes[NodeIdx]))
        {
            return;
        }

        BuildChildren(FTreeNodeID{NodeIdx}, Context);
        const bool bShowEveryChild = bFiltered && !Nodes[NodeIdx].bMatchBelow;
        for (int32 i = 0; i < Nodes[NodeIdx].Children.Num(); ++i)
        {
            AppendVisibleSubtree(Nodes[NodeIdx].Children[i], Context, bShowEveryChild);
        }
    }

    void FTreeListView::SetNodeOpen(int32 NodeIdx, bool bOpen, const FTreeListViewContext& Context)
    {
        if (IsNodeOpen(Nodes[NodeIdx]) == bOpen)
        {
            return;
        }

        if (bFiltered)
        {
            Nodes[NodeIdx].bFilterToggled = !Nodes[NodeIdx].bFilterToggled;
        }
        else
        {
            Nodes[NodeIdx].State.bExpanded = bOpen;
        }
        bVisibleListDirty = true;

        if (bOpen)
        {
            BuildChildren(FTreeNodeID{NodeIdx}, Context);
        }
    }

    TVector<FTreeNodeID> FTreeListView::GetDisplayedRows(const FTreeListViewContext& Context)
    {
        RebuildIfDirty(Context);
        RefreshVisibleList(Context);

        TVector<FTreeNodeID> Rows;
        Rows.Reserve(VisibleList.Num());
        for (int32 NodeIdx : VisibleList)
        {
            Rows.Add(FTreeNodeID{NodeIdx});
        }
        return Rows;
    }

    int32 FTreeListView::FindCursorRow() const
    {
        int32 FirstSelected = Constants::kIndexNone;
        for (int32 Row = 0; Row < VisibleList.Num(); ++Row)
        {
            const FNode& Node = Nodes[VisibleList[Row]];
            if (!Node.bAlive || !Node.State.bSelected)
            {
                continue;
            }
            if (VisibleList[Row] == SelectionCursor)
            {
                return Row;
            }
            FirstSelected = FirstSelected == Constants::kIndexNone ? Row : FirstSelected;
        }
        return FirstSelected;
    }

    bool FTreeListView::NavigateRows(ImGuiKey Key, bool bShift, const FTreeListViewContext& Context)
    {
        RefreshVisibleList(Context);
        if (VisibleList.IsEmpty())
        {
            return false;
        }

        const int32 LastRow = VisibleList.Num() - 1;
        const int32 CursorRow = FindCursorRow();
        const int32 CursorNode = CursorRow >= 0 ? VisibleList[CursorRow] : Constants::kIndexNone;
        const bool bCursorOpen = CursorNode >= 0 && IsNodeOpen(Nodes[CursorNode]);
        const bool bCursorHasChildren = CursorNode >= 0 && (!Nodes[CursorNode].Children.IsEmpty() || Nodes[CursorNode].bHasLazyChildren);

        int32 TargetRow = CursorRow;
        switch (Key)
        {
        case ImGuiKey_DownArrow:  TargetRow = Math::Min(CursorRow + 1, LastRow); break;
        case ImGuiKey_UpArrow:    TargetRow = Math::Max(CursorRow - 1, 0);       break;
        case ImGuiKey_Home:       TargetRow = 0;                                 break;
        case ImGuiKey_End:        TargetRow = LastRow;                           break;

        case ImGuiKey_RightArrow:
            if (!bCursorHasChildren)
            {
                return false;
            }
            if (!bCursorOpen)
            {
                SetNodeOpen(CursorNode, true, Context);
                return true;
            }
            TargetRow = Math::Min(CursorRow + 1, LastRow);
            break;

        case ImGuiKey_LeftArrow:
            if (bCursorOpen && bCursorHasChildren)
            {
                SetNodeOpen(CursorNode, false, Context);
                return true;
            }
            TargetRow = CursorNode >= 0 ? VisibleList.Find(Nodes[CursorNode].ParentIdx) : Constants::kIndexNone;
            break;

        default:
            return false;
        }

        if (TargetRow < 0 || TargetRow == CursorRow)
        {
            return false;
        }

        const int32 TargetNode = VisibleList[TargetRow];
        ClickRow(FTreeNodeID{TargetNode}, bShift, false, Context);
        PendingScrollNode = TargetNode;
        bScrollCentersRow = false;
        return true;
    }

    void FTreeListView::HandleKeyboard(const FTreeListViewContext& Context)
    {
        if (RenamingNode >= 0 || ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive())
        {
            return;
        }

        // Without the child window flag, which also counts this list's own context menu and would take its arrow keys.
        const bool bFocused = ImGui::IsWindowFocused();
        if ((bFocused || ImGui::IsWindowHovered()) && ImGui::IsKeyPressed(ImGuiKey_F2, false))
        {
            const int32 Row = FindCursorRow();
            if (Row >= 0 && Nodes[VisibleList[Row]].Display.bAllowRenaming)
            {
                ImGuiX::LockKeyThisFrame(ImGuiKey_F2);
                BeginRename(FTreeNodeID{VisibleList[Row]});
            }
        }

        const ImGuiIO& IO = ImGui::GetIO();
        if (!bFocused || IO.KeyCtrl || IO.KeyAlt)
        {
            return;
        }

        // Owned every frame, which keeps ImGui's own navigation from moving its focus outline with the same press.
        const ImGuiID Owner = ImGui::GetCurrentWindow()->ID;
        for (const ImGuiKey Key : { ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_Home, ImGuiKey_End })
        {
            ImGui::SetKeyOwner(Key, Owner);
            if (ImGui::IsKeyPressed(Key, ImGuiInputFlags_Repeat, Owner))
            {
                NavigateRows(Key, IO.KeyShift, Context);
                ImGuiX::LockKeyThisFrame(Key);
            }
        }
    }

    ETreeDropZone FTreeListView::DropZoneAt(float RowTop, float RowBottom, float Y, bool bRowOpen)
    {
        const float Edge = (RowBottom - RowTop) * 0.25f;
        if (Y < RowTop + Edge)
        {
            return ETreeDropZone::Before;
        }
        return Y > RowBottom - Edge && !bRowOpen ? ETreeDropZone::After : ETreeDropZone::Onto;
    }

    void FTreeListView::DrawSingleRow(int32 NodeIdx, const FTreeListViewContext& Context)
    {
        FNode& Node = Nodes[NodeIdx];
        FTreeNodeDisplay& Display = Node.Display;
        FTreeNodeState& State = Node.State;
        const bool bDeclaresChildren = !Node.Children.IsEmpty() || Node.bHasLazyChildren;
        const float kIndentPerDepth = Context.IndentPerDepth;

        // Depth is cached because row callbacks can reallocate Nodes and invalidate these references.
        const int32  RowDepth       = Node.Depth;
        const uint32 VersionAtEntry = StructureVersion;

        ImGui::PushID(NodeIdx);

        if (RowDepth > 0)
        {
            ImGui::Indent(RowDepth * kIndentPerDepth);
        }

        // DrawLinesNone because this is a flattened list; the connector elbows are drawn by hand below.
        ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_DrawLinesNone
            | ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_NoTreePushOnOpen;

        if (!bDeclaresChildren)
        {
            Flags |= ImGuiTreeNodeFlags_Leaf;
        }
        else
        {
            ImGui::SetNextItemOpen(IsNodeOpen(Node));
            // Double-click toggles anywhere on the row, so a single click can select without collapsing.
            Flags |= ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
        }

        if (State.bSelected)
        {
            Flags |= ImGuiTreeNodeFlags_Selected;
        }

        // A row a filter only kept to place a match below it reads fainter than the matches.
        ImVec4 TextColor = Display.DisplayColor;
        if (State.bDimmed || (bFiltered && !Node.bFilterMatch))
        {
            TextColor.w *= 0.4f;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, TextColor);

        // Selection paints the table ROW, not the node's frame, so it covers the row's full height and width.
        if (State.bSelected)
        {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, EditorColors::U32(EditorColors::WithAlpha(EditorColors::Accent(), 0.30f)));
        }

        // Closes what this row still has open when a callback restructures the tree; mirrors the tail.
        auto UnwindRow = [&]()
        {
            if (RowDepth > 0)
            {
                ImGui::Unindent(RowDepth * kIndentPerDepth);
            }
            ImGui::PopID();
        };

        const ImVec2 RowCursorScreenPos = ImGui::GetCursorScreenPos();
        const ImGuiStyle& LabelStyle = ImGui::GetStyle();
        const float LabelX = RowCursorScreenPos.x + ImGui::GetFontSize() + LabelStyle.FramePadding.x * 2.0f;
        const float LabelY = RowCursorScreenPos.y + LabelStyle.FramePadding.y;

        // The toggles are laid out first, so the name is cut short in front of them rather than drawn underneath.
        const float ButtonWidth = ImGui::GetFrameHeight();
        const float RowRightX   = RowCursorScreenPos.x + ImGui::GetContentRegionAvail().x;
        const float IconWidth   = Display.IconText.IsEmpty() ? 0.0f : ImGui::CalcTextSize(*Display.IconText).x;
        const float NameStartX  = LabelX + IconWidth + ImGui::GetFontSize() * kMinNameWidthInFonts;

        // Judged from the row's rect, since it is not submitted yet and a hovered toggle takes hover from the node.
        const ImRect RowRect(ImVec2(ImGui::GetWindowPos().x, RowCursorScreenPos.y), ImVec2(RowRightX, RowCursorScreenPos.y + ButtonWidth));
        const bool bRowHovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(RowRect.Min, RowRect.Max);

        // The leftmost toggles give way first.
        uint8 ShownToggles = 0;
        int32 TrailingCount = 0;
        for (int32 Index = Context.Toggles.Num() - 1; Index >= 0; --Index)
        {
            const uint8 Bit = static_cast<uint8>(1u << Index);
            const bool bWanted = (State.ShownToggles & Bit) != 0 && (!Context.Toggles[Index].bQuiet || bRowHovered || State.bSelected || (State.OffToggles & Bit) != 0);
            if (bWanted && NameStartX + (TrailingCount + 1) * ButtonWidth <= RowRightX)
            {
                ShownToggles |= Bit;
                ++TrailingCount;
            }
        }
        const float LabelClipX = RowRightX - TrailingCount * ButtonWidth - LabelStyle.ItemInnerSpacing.x;

        // Scoped to the node, since pushing it wider also blanks selected rows in menus and tooltips.
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        const bool bNowExpanded = ImGui::TreeNodeEx("##TreeNode", Flags);
        ImGui::PopStyleColor();

        const ImVec2 RowMin = ImGui::GetItemRectMin();
        const ImVec2 RowMax = ImGui::GetItemRectMax();
        if (bRowHovered && !State.bSelected)
        {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, EditorColors::U32(EditorColors::RowBgHovered()));
        }
        if (State.bSelected)
        {
            const ImVec2 BarMin(ImGui::GetWindowPos().x, RowMin.y);
            ImGui::GetWindowDrawList()->AddRectFilled(BarMin, ImVec2(BarMin.x + 3.0f, RowMax.y), EditorColors::U32(EditorColors::Accent()));
        }

        const bool bRenaming = RenamingNode == NodeIdx;
        if (!bRenaming)
        {
            ImDrawList* LabelDL = ImGui::GetWindowDrawList();
            const char* Label    = *Display.DisplayName;
            const char* LabelEnd = Label + Display.DisplayName.Len();
            const ImVec2 LabelSize = ImGui::CalcTextSize(Label, LabelEnd);
            ImGui::RenderTextEllipsis(LabelDL, ImVec2(LabelX, LabelY), ImVec2(LabelClipX, LabelY + LabelSize.y), LabelClipX, Label, LabelEnd, &LabelSize);

            if (!Display.IconText.IsEmpty())
            {
                LabelDL->AddText(ImVec2(LabelX, LabelY), ImGui::GetColorU32(Display.IconColor), *Display.IconText);
            }

            float NameEndX = LabelX + LabelSize.x + LabelStyle.ItemInnerSpacing.x * 2.0f;
            if (!Display.DetailText.IsEmpty() && NameEndX < LabelClipX)
            {
                const char* Detail    = *Display.DetailText;
                const char* DetailEnd = Detail + Display.DetailText.Len();
                const ImVec2 DetailSize = ImGui::CalcTextSize(Detail, DetailEnd);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
                ImGui::RenderTextEllipsis(LabelDL, ImVec2(NameEndX, LabelY), ImVec2(LabelClipX, LabelY + DetailSize.y), LabelClipX, Detail, DetailEnd, &DetailSize);
                ImGui::PopStyleColor();
                NameEndX += DetailSize.x + LabelStyle.ItemInnerSpacing.x * 2.0f;
            }

            // A collapsed parent says how much it hides, while there is room past its name.
            const int32 ChildCount = Display.ChildCount >= 0 ? Display.ChildCount : Node.Children.Num();
            if (!bNowExpanded && ChildCount > 0)
            {
                char Count[16];
                snprintf(Count, sizeof(Count), "%d", ChildCount);
                if (NameEndX + ImGui::CalcTextSize(Count).x <= LabelClipX)
                {
                    LabelDL->AddText(ImVec2(NameEndX, LabelY), EditorColors::U32(EditorColors::TextMuted()), Count);
                }
            }
        }

        {
            ImDrawList* DL = ImGui::GetWindowDrawList();
            const ImGuiStyle& LineStyle = ImGui::GetStyle();
            const ImVec2 ItemMin = ImGui::GetItemRectMin();
            const ImVec2 ItemMax = ImGui::GetItemRectMax();
            // Rows are flush (CellPadding.y is forced to 0 above), so the item's own edges already meet the next row's.
            const float LineTop = ItemMin.y;
            const float LineBot = ItemMax.y;
            const float MidY    = (ItemMin.y + ItemMax.y) * 0.5f;
            const float BaseX   = RowCursorScreenPos.x - Node.Depth * kIndentPerDepth;
            const float Gutter  = ImGui::GetFontSize() * 0.5f + LineStyle.FramePadding.x;
            const ImU32 LineCol = ImGui::GetColorU32(ImGuiCol_Text, 0.22f);
            constexpr float LineThickness = 1.5f;

            if (Node.Depth > 0)
            {
                bool LastChild[64];
                const int32 MaxDepth = Node.Depth < 63 ? Node.Depth : 63;
                for (int32 d = 0; d < 64; ++d)
                {
                    LastChild[d] = true;
                }

                int32 Cur = NodeIdx;
                for (int32 d = MaxDepth; d >= 1 && Cur >= 0; --d)
                {
                    const int32 PIdx = Nodes[Cur].ParentIdx;
                    LastChild[d] = (PIdx < 0) || Nodes[PIdx].LastShownChild == Cur;
                    Cur = PIdx;
                }

                for (int32 d = 1; d <= MaxDepth; ++d)
                {
                    const float VLineX = BaseX + (d - 1) * kIndentPerDepth + Gutter;
                    if (d < MaxDepth)
                    {
                        // Ancestor gutter, drawn only while that ancestor still has siblings below.
                        if (!LastChild[d])
                        {
                            DL->AddLine(ImVec2(VLineX, LineTop), ImVec2(VLineX, LineBot), LineCol, LineThickness);
                        }
                    }
                    else
                    {
                        // Drop in from above, elbow across to the arrow, continue down when not last.
                        DL->AddLine(ImVec2(VLineX, LineTop), ImVec2(VLineX, MidY), LineCol, LineThickness);
                        DL->AddLine(ImVec2(VLineX, MidY), ImVec2(BaseX + d * kIndentPerDepth + Gutter, MidY), LineCol, LineThickness);
                        if (!LastChild[d])
                        {
                            DL->AddLine(ImVec2(VLineX, MidY), ImVec2(VLineX, LineBot), LineCol, LineThickness);
                        }
                    }
                }
            }

            // Drop a stub from this node's own arrow down toward its first visible child.
            if (bNowExpanded && !Node.Children.IsEmpty())
            {
                const float ChildLineX = BaseX + Node.Depth * kIndentPerDepth + Gutter;
                DL->AddLine(ImVec2(ChildLineX, MidY), ImVec2(ChildLineX, LineBot), LineCol, LineThickness);
            }
        }


        if (Context.ItemContextMenuFunction
            && ImGui::IsItemHovered()
            && ImGui::IsMouseClicked(ImGuiMouseButton_Right)
            && !State.bSelected)
        {
            SetSelection(FTreeNodeID{NodeIdx}, Context, true);
        }
        
        if (Context.ItemContextMenuFunction)
        {
            ImGui::OpenPopupOnItemClick("ItemContextMenu", ImGuiPopupFlags_MouseButtonRight);
        }

        const bool bTreeNodeDoubleClicked = ImGui::IsItemHovered()
            && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)
            && !ImGui::IsItemToggledOpen();

        if (bRenaming)
        {
            DrawRenameField(NodeIdx, ImVec2(LabelX, RowMin.y), LabelClipX - LabelX, Context);
        }

        ImGui::PopStyleColor(); // text color

        // Selects only; expansion belongs to the arrow and to double-click.
        bool bTreeNodeClicked = !bRenaming && ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen();

        if (ImGui::IsItemHovered())
        {
            if (Context.HoveredFunction)
            {
                Context.HoveredFunction(*this, FTreeNodeID{NodeIdx});
            }
            
            // Nothing is a shortcut while a text field owns the keyboard, or Delete kills the renamed row.
            if (!ImGui::GetIO().WantTextInput)
            {
                for (int Key = ImGuiKey_NamedKey_BEGIN; Key < ImGuiKey_NamedKey_END; Key++)
                {
                    if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(Key)))
                    {
                        if (HandleKeyPressed(Context, FTreeNodeID{NodeIdx}, (ImGuiKey)Key))
                        {
                            break;
                        }
                    }
                }
            }
        }

        if (!bRenaming && ImGui::BeginDragDropSource())
        {
            if (Context.SetDragDropFunction)
            {
                Context.SetDragDropFunction(*this, FTreeNodeID{NodeIdx});
            }

            ImGui::TextUnformatted(*Display.DisplayName);
            ImGui::EndDragDropSource();
        }

        if (ImGui::BeginDragDropTarget())
        {
            if (Context.DragDropFunction)
            {
                const bool bCanDropBeside = Context.CanDropBesideFunction && Context.CanDropBesideFunction(*this, FTreeNodeID{NodeIdx});
                const ETreeDropZone Zone = bCanDropBeside ? DropZoneAt(RowMin.y, RowMax.y, ImGui::GetMousePos().y, bNowExpanded) : ETreeDropZone::Onto;
                if (Zone != ETreeDropZone::Onto)
                {
                    const float LineY = Zone == ETreeDropZone::Before ? RowMin.y : RowMax.y;
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(LabelX, LineY), ImVec2(RowRightX, LineY), EditorColors::U32(EditorColors::Accent()), 2.0f);
                }
                Context.DragDropFunction(*this, FTreeNodeID{NodeIdx}, Zone);
            }

            ImGui::EndDragDropTarget();
        }

        // A drop or a rename restructures the tree here, freeing nodes and reallocating Nodes, so nothing below may run.
        if (StructureVersion != VersionAtEntry)
        {
            UnwindRow();
            return;
        }

        DrawTreeNodeTooltip(Display);

        if (Context.ItemContextMenuFunction)
        {
            // Opened above via OpenPopupOnItemClick; here we only draw it.
            if (ImGui::BeginPopup("ItemContextMenu"))
            {
                Context.ItemContextMenuFunction(*this, FTreeNodeID{NodeIdx});
                ImGui::EndPopup();
            }
        }

        // Same again, since a context menu entry is just as free to delete this row's entity.
        if (StructureVersion != VersionAtEntry)
        {
            UnwindRow();
            return;
        }

        bool bMouseOverTrailingButton = false;
        int32 ClickedToggle = Constants::kIndexNone;
        if (TrailingCount > 0)
        {
            const float RowHeight = ImGui::GetFrameHeight();

            ImGui::SameLine();
            const float RightEdgeX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
            ImGui::SetCursorPosX(RightEdgeX - TrailingCount * ButtonWidth);

            // Keeping the row's vertical padding puts the buttons on the node's baseline, or the row grows by that padding below.
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));

            for (int32 Index = 0; Index < Context.Toggles.Num(); ++Index)
            {
                const uint8 Bit = static_cast<uint8>(1u << Index);
                if ((ShownToggles & Bit) == 0)
                {
                    continue;
                }

                // Quiet until the row is hovered, while a toggle that is off stays readable as the exception.
                const FTreeRowToggle& Toggle = Context.Toggles[Index];
                const bool bOff = (State.OffToggles & Bit) != 0;
                const bool bInheritedOff = (State.InheritedOffToggles & Bit) != 0;
                const ImVec4 IconColor = bOff ? EditorColors::Warning()
                    : !bInheritedOff && (bRowHovered || State.bSelected) ? EditorColors::TextPrimary() : EditorColors::TextMuted();

                ImGui::PushID(Index);
                ImGui::PushStyleColor(ImGuiCol_Text, IconColor);
                ImGui::Button(bOff || bInheritedOff ? Toggle.IconOff : Toggle.IconOn, ImVec2(ButtonWidth, RowHeight));
                ImGui::PopStyleColor();
                if (ImGui::IsItemActivated())
                {
                    ClickedToggle = Index;
                }
                bMouseOverTrailingButton |= ImGui::IsItemHovered();
                ImGuiX::TextTooltip("{}", *Toggle.Tooltip != '\0' ? Toggle.Tooltip : *Display.TooltipNotice);
                ImGui::PopID();
                ImGui::SameLine(0.0f, 0.0f);
            }

            ImGui::NewLine();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        // Called last, since an owner may add or remove rows and invalidate everything held here.
        if (ClickedToggle != Constants::kIndexNone && Context.Toggles[ClickedToggle].ClickedFunction)
        {
            Context.Toggles[ClickedToggle].ClickedFunction(*this, FTreeNodeID{NodeIdx});
            UnwindRow();
            return;
        }

        if (bTreeNodeClicked && !bMouseOverTrailingButton)
        {
            ClickRow(FTreeNodeID{NodeIdx}, ImGui::GetIO().KeyShift, ImGui::GetIO().KeyCtrl, Context);
        }

        if (bTreeNodeDoubleClicked && !bMouseOverTrailingButton && Context.ItemDoubleClickedFunction)
        {
            Context.ItemDoubleClickedFunction(*this, FTreeNodeID{NodeIdx});
        }

        if (bDeclaresChildren && StructureVersion == VersionAtEntry && bNowExpanded != IsNodeOpen(Nodes[NodeIdx]))
        {
            SetNodeOpen(NodeIdx, bNowExpanded, Context);
        }

        UnwindRow();
    }

    void FTreeListView::DrawRenameField(int32 NodeIdx, const ImVec2& Position, float Width, const FTreeListViewContext& Context)
    {
        ImGui::SetCursorScreenPos(Position);
        ImGui::SetNextItemWidth(Width);
        if (bFocusRenameField)
        {
            ImGui::SetKeyboardFocusHere();
        }

        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.1f, 0.1f, 0.1f, 1.0f));
        const bool bAccepted = ImGuiX::InputText("##EditLabel", EditLabel, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleColor();

        // Asked for until it arrives, since a menu closing in the same frame can take the keyboard back.
        bFocusRenameField &= !ImGui::IsItemActive();

        // Escape, Tab and a click elsewhere all take the keyboard away, which drops the edit.
        if (!bAccepted && !ImGui::IsItemDeactivated())
        {
            return;
        }

        RenamingNode = -1;
        const FString NewName = Move(EditLabel);
        EditLabel.Reset();
        if (bAccepted && Context.RenameFunction)
        {
            Context.RenameFunction(*this, FTreeNodeID{NodeIdx}, NewName);
        }
    }

    void FTreeListView::BeginRename(FTreeNodeID Handle)
    {
        if (!IsValid(Handle) || !Nodes[Handle.Index].Display.bAllowRenaming)
        {
            return;
        }

        // The icon leads the label to reserve its own room, so the name starts past it.
        const FTreeNodeDisplay& Display = Nodes[Handle.Index].Display;
        FStringView Name = Display.DisplayName;
        if (!Display.IconText.IsEmpty() && Name.StartsWith(Display.IconText))
        {
            Name = Name.Mid(Display.IconText.Len());
            while (!Name.IsEmpty() && Name[0] == ' ')
            {
                Name = Name.Mid(1);
            }
        }

        EditLabel = FString(Name);
        RenamingNode = Handle.Index;
        bFocusRenameField = true;
        PendingScrollNode = Handle.Index;
        bScrollCentersRow = false;
    }

    void FTreeListView::BuildChildren(FTreeNodeID Handle, const FTreeListViewContext& Context)
    {
        if (IsValid(Handle) && Nodes[Handle.Index].bHasLazyChildren && !Nodes[Handle.Index].bChildrenBuilt)
        {
            EnsureChildrenBuilt(Handle.Index, Context);
        }
    }

    void FTreeListView::ExpandNode(FTreeNodeID Handle, const FTreeListViewContext& Context)
    {
        if (!IsValid(Handle))
        {
            return;
        }

        BuildChildren(Handle, Context);

        if (!Nodes[Handle.Index].State.bExpanded)
        {
            Nodes[Handle.Index].State.bExpanded = true;
            bVisibleListDirty = true;
        }
    }

    void FTreeListView::RequestScrollToNode(FTreeNodeID Handle)
    {
        if (!IsValid(Handle))
        {
            return;
        }

        // Ancestors already exist, so they only need expanding to reach the visible list.
        for (int32 Cursor = Nodes[Handle.Index].ParentIdx; Cursor >= 0; Cursor = Nodes[Cursor].ParentIdx)
        {
            if (!Nodes[Cursor].State.bExpanded)
            {
                Nodes[Cursor].State.bExpanded = true;
                bVisibleListDirty = true;
            }
        }

        PendingScrollNode = Handle.Index;
        bScrollCentersRow = true;
    }

    void FTreeListView::EnsureChildrenBuilt(int32 NodeIdx, const FTreeListViewContext& Context)
    {
        if (!Context.BuildChildrenFunction)
        {
            Nodes[NodeIdx].bChildrenBuilt = true;
            return;
        }

        Context.BuildChildrenFunction(*this, FTreeNodeID{NodeIdx});
        Nodes[NodeIdx].bChildrenBuilt = true;
    }

    int32 FTreeListView::AllocNode()
    {
        int32 Idx;
        if (!FreeList.IsEmpty())
        {
            Idx = FreeList.Last();
            FreeList.Pop();
            Nodes[Idx] = FNode{};
        }
        else
        {
            Idx = Nodes.Num();
            Nodes.Emplace();
        }
        Nodes[Idx].bAlive = true;
        ++AliveCount;
        ++StructureVersion;
        return Idx;
    }

    FTreeNodeID FTreeListView::CreateNode(FTreeNodeID Parent, FStringView Name, uint64 Hash)
    {
        const int32 Idx = AllocNode();

        const uint64 NodeHash = (Hash == 0) ? Hash::GetHash64(Name.GetData(), Name.Len()) : Hash;

        int32 ParentDepth = -1;
        if (Parent.IsValid() && Parent.Index < Nodes.Num() && Nodes[Parent.Index].bAlive)
        {
            ParentDepth = Nodes[Parent.Index].Depth;
            Nodes[Parent.Index].Children.Add(Idx);
            // Do NOT set bChildrenBuilt, since explicit CreateNode can mix with the lazy build callback.
        }
        else
        {
            Roots.Add(Idx);
        }

        FNode& Node = Nodes[Idx];
        Node.Hash = NodeHash;
        Node.ParentIdx = (ParentDepth >= 0) ? Parent.Index : -1;
        Node.Depth = ParentDepth + 1;
        Node.Display.DisplayName = FStringView(Name.GetData(), Name.Len());
        Node.Display.TooltipText = FStringView(Name.GetData(), Name.Len());
        Node.State.bExpanded = ExpandedHashes.Contains(NodeHash);

        bVisibleListDirty = true;
        return FTreeNodeID{Idx};
    }

    void FTreeListView::SortInChildren(FTreeNodeID Parent, const TVector<FTreeNodeID>& Added, TFunctionRef<bool(FTreeNodeID, FTreeNodeID)> Less)
    {
        TVector<int32>& Siblings = IsValid(Parent) ? Nodes[Parent.Index].Children : Roots;
        const auto LessByIndex = [&Less](int32 A, int32 B) { return Less(FTreeNodeID{A}, FTreeNodeID{B}); };

        THashSet<int32> Moving;
        TVector<int32> Moved;
        Moved.Reserve(Added.Num());
        for (FTreeNodeID Handle : Added)
        {
            if (IsValid(Handle) && Nodes[Handle.Index].ParentIdx == (IsValid(Parent) ? Parent.Index : -1) && Moving.TryAdd(Handle.Index))
            {
                Moved.Add(Handle.Index);
            }
        }
        if (Moved.IsEmpty())
        {
            return;
        }
        Algo::Sort(Moved, LessByIndex);

        TVector<int32> Settled;
        Settled.Reserve(Siblings.Num());
        for (int32 Sibling : Siblings)
        {
            if (!Moving.Contains(Sibling))
            {
                Settled.Add(Sibling);
            }
        }

        // One binary search per moved row and one pass over the rest, so a few rows joining a huge list stay cheap.
        Siblings.Reset();
        auto Next = Settled.begin();
        for (int32 Row : Moved)
        {
            const auto Place = Algo::UpperBound(Next, Settled.end(), Row, LessByIndex);
            for (; Next != Place; ++Next)
            {
                Siblings.Add(*Next);
            }
            Siblings.Add(Row);
        }
        for (; Next != Settled.end(); ++Next)
        {
            Siblings.Add(*Next);
        }

        bVisibleListDirty = true;
    }

    void FTreeListView::RemoveNode(FTreeNodeID Handle)
    {
        if (!IsValid(Handle))
        {
            return;
        }

        UnlinkFromParent(Handle.Index);
        RemoveSubtree(Handle.Index);

        bVisibleListDirty = true;
    }

    void FTreeListView::RemoveNodes(const TVector<FTreeNodeID>& Handles)
    {
        TVector<int32> Parents;
        Parents.Reserve(Handles.Num());
        for (FTreeNodeID Handle : Handles)
        {
            if (IsValid(Handle) && !Nodes[Handle.Index].bPendingRemoval)
            {
                Nodes[Handle.Index].bPendingRemoval = true;
                Parents.Add(Nodes[Handle.Index].ParentIdx);
            }
        }
        if (Parents.IsEmpty())
        {
            return;
        }

        Algo::Sort(Parents);
        Parents.SetNum(static_cast<int32>(Algo::Unique(Parents) - Parents.begin()));
        const auto IsRemoved = [this](int32 Child) { return Nodes[Child].bPendingRemoval; };
        for (int32 ParentIdx : Parents)
        {
            TVector<int32>& Siblings = ParentIdx >= 0 ? Nodes[ParentIdx].Children : Roots;
            Siblings.RemoveAll(IsRemoved);
        }

        // A handle inside another's subtree died with it, which the alive check skips.
        for (FTreeNodeID Handle : Handles)
        {
            if (IsValid(Handle) && Nodes[Handle.Index].bPendingRemoval)
            {
                RemoveSubtree(Handle.Index);
            }
        }

        bVisibleListDirty = true;
    }

    void FTreeListView::UnlinkFromParent(int32 Idx)
    {
        const int32 ParentIdx = Nodes[Idx].ParentIdx;
        if (ParentIdx >= 0)
        {
            auto& Children = Nodes[ParentIdx].Children;
            Children.Remove(Idx);
        }
        else
        {
            Roots.Remove(Idx);
        }
    }

    void FTreeListView::RemoveSubtree(int32 RootIdx)
    {
        TVector<int32> Stack;
        Stack.Add(RootIdx);
        while (!Stack.IsEmpty())
        {
            const int32 Cur = Stack.Last();
            Stack.Pop();

            // Push children first so we can free them too.
            for (int32 Child : Nodes[Cur].Children)
            {
                Stack.Add(Child);
            }

            DestroyNodeData(Cur);
        }
    }

    void FTreeListView::DestroyNodeData(int32 Idx)
    {
        FNode& Node = Nodes[Idx];

        // So a row that comes back, through an undo or a move to another parent, opens as it was.
        if (Node.State.bExpanded)
        {
            ExpandedHashes.Add(Node.Hash);
        }
        else
        {
            ExpandedHashes.Remove(Node.Hash);
        }
        if (RenamingNode == Idx)
        {
            RenamingNode = -1;
        }

        if (Node.UserData != nullptr && Node.UserDataDeleter != nullptr)
        {
            Node.UserDataDeleter(Node.UserData);
            Node.UserData = nullptr;
            Node.UserDataDeleter = nullptr;
        }
        Node.Children.Reset();
        Node.bAlive = false;
        Node.bChildrenBuilt = false;
        Node.bHasLazyChildren = false;
        Node.bPendingRemoval = false;
        FreeList.Add(Idx);
        --AliveCount;
        ++StructureVersion;
    }

    void FTreeListView::MarkHasLazyChildren(FTreeNodeID Handle, bool bHasLazy)
    {
        if (!IsValid(Handle))
        {
            return;
        }
        FNode& Node = Nodes[Handle.Index];
        Node.bHasLazyChildren = bHasLazy;
        if (bHasLazy)
        {
            Node.bChildrenBuilt = false;
            bVisibleListDirty |= IsNodeOpen(Node);
        }
    }

    bool FTreeListView::IsValid(FTreeNodeID Handle) const
    {
        return Handle.IsValid()
            && Handle.Index < Nodes.Num()
            && Nodes[Handle.Index].bAlive;
    }

    FTreeNodeID FTreeListView::GetParentNode(FTreeNodeID Handle) const
    {
        if (!IsValid(Handle))
        {
            return InvalidTreeNode;
        }
        const int32 ParentIdx = Nodes[Handle.Index].ParentIdx;
        return ParentIdx >= 0 ? FTreeNodeID{ParentIdx} : InvalidTreeNode;
    }

    int32 FTreeListView::NumChildNodes(FTreeNodeID Handle) const
    {
        if (!Handle.IsValid())
        {
            return Roots.Num();
        }

        if (!IsValid(Handle))
        {
            return 0;
        }

        return Nodes[Handle.Index].Children.Num();
    }

    FTreeNodeID FTreeListView::GetChildNode(FTreeNodeID Handle, int32 ChildIndex) const
    {
        if (ChildIndex < 0)
        {
            return InvalidTreeNode;
        }

        if (!Handle.IsValid())
        {
            return ChildIndex < Roots.Num() ? FTreeNodeID{Roots[ChildIndex]} : InvalidTreeNode;
        }

        if (!IsValid(Handle))
        {
            return InvalidTreeNode;
        }

        const TVector<int32>& Children = Nodes[Handle.Index].Children;
        return ChildIndex < Children.Num() ? FTreeNodeID{Children[ChildIndex]} : InvalidTreeNode;
    }

    void FTreeListView::SetSelectionSilent(FTreeNodeID Handle)
    {
        if (!IsValid(Handle))
        {
            return;
        }

        for (FNode& Node : Nodes)
        {
            if (Node.bAlive)
            {
                Node.State.bSelected = false;
            }
        }

        Nodes[Handle.Index].State.bSelected = true;
    }

    void FTreeListView::SetSelection(FTreeNodeID Item, const FTreeListViewContext& Context, bool bShouldClear)
    {
        // true = plain-click (replace); false = Ctrl-click (toggle). Single-select consumers ignore bShouldClear.
        if (bShouldClear)
        {
            for (FNode& Node : Nodes)
            {
                if (Node.bAlive)
                {
                    Node.State.bSelected = false;
                }
            }

            if (IsValid(Item))
            {
                Nodes[Item.Index].State.bSelected = true;
            }
        }
        else if (IsValid(Item))
        {
            Nodes[Item.Index].State.bSelected = !Nodes[Item.Index].State.bSelected;
        }

        if (Context.ItemSelectedFunction)
        {
            Context.ItemSelectedFunction(*this, Item, bShouldClear);
        }
    }

    void FTreeListView::ClickRow(FTreeNodeID Row, bool bShift, bool bCtrl, const FTreeListViewContext& Context)
    {
        if (!IsValid(Row))
        {
            return;
        }

        RefreshVisibleList(Context);
        SelectionCursor = Row.Index;

        const int32 TargetRow = VisibleList.Find(Row.Index);
        const int32 AnchorRow = bShift && Context.bAllowRangeSelect && TargetRow >= 0 ? FindRangeAnchorRow(TargetRow) : -1;
        if (AnchorRow < 0)
        {
            SetSelection(Row, Context, !bCtrl);
            SelectionAnchor = Row.Index;
            return;
        }

        // The anchor stays put, so a second shift-click grows or shrinks the same run.
        SelectRange(AnchorRow, TargetRow, Context, !bCtrl);
    }

    int32 FTreeListView::FindRangeAnchorRow(int32 TargetRow) const
    {
        // The last plain click, while it is still shown and still selected.
        if (SelectionAnchor >= 0 && SelectionAnchor != VisibleList[TargetRow] && IsValid(FTreeNodeID{SelectionAnchor}) && Nodes[SelectionAnchor].State.bSelected)
        {
            if (const int32 AnchorRow = VisibleList.Find(SelectionAnchor); AnchorRow != Constants::kIndexNone)
            {
                return AnchorRow;
            }
        }

        // Otherwise the selection came from elsewhere, such as the viewport or a rebuild, and the nearest selected row stands in.
        int32 Best = -1;
        for (int32 i = 0; i < VisibleList.Num(); ++i)
        {
            if (i != TargetRow && Nodes[VisibleList[i]].bAlive && Nodes[VisibleList[i]].State.bSelected
                && (Best < 0 || Math::Abs(i - TargetRow) < Math::Abs(Best - TargetRow)))
            {
                Best = i;
            }
        }
        return Best;
    }

    void FTreeListView::SelectRange(int32 FromRow, int32 ToRow, const FTreeListViewContext& Context, bool bShouldClear)
    {
        if (bShouldClear)
        {
            for (FNode& Node : Nodes)
            {
                if (Node.bAlive)
                {
                    Node.State.bSelected = false;
                }
            }
        }

        // Walked from the anchor, so the clicked row is reported last and becomes the one the details panel shows.
        bool bFirst = bShouldClear;
        const int32 Step = FromRow <= ToRow ? 1 : -1;
        for (int32 i = FromRow; i != ToRow + Step; i += Step)
        {
            const int32 NodeIdx = VisibleList[i];
            if (!Nodes[NodeIdx].bAlive)
            {
                continue;
            }

            // Extending must not re-report an already-selected row, which the consumer would toggle off.
            const bool bWasSelected = Nodes[NodeIdx].State.bSelected;
            Nodes[NodeIdx].State.bSelected = true;

            if (Context.ItemSelectedFunction && (bFirst || !bWasSelected))
            {
                Context.ItemSelectedFunction(*this, FTreeNodeID{NodeIdx}, bFirst);
            }

            bFirst = false;
        }
    }

    bool FTreeListView::HandleKeyPressed(const FTreeListViewContext& Context, FTreeNodeID Item, ImGuiKey Key)
    {
        if (Context.KeyPressedFunction)
        {
            return Context.KeyPressedFunction(*this, Item, Key);
        }

        return false;
    }

    void FTreeListView::ClearSelections(const FTreeListViewContext& Context)
    {
        for (FNode& Node : Nodes)
        {
            if (Node.bAlive)
            {
                Node.State.bSelected = false;
            }
        }

        if (Context.ItemSelectedFunction)
        {
            Context.ItemSelectedFunction(*this, InvalidTreeNode, true);
        }
    }

    void FTreeListView::RecomputeDepthsRecursive(int32 NodeIdx, int32 Depth)
    {
        Nodes[NodeIdx].Depth = Depth;
        for (int32 Child : Nodes[NodeIdx].Children)
        {
            RecomputeDepthsRecursive(Child, Depth + 1);
        }
    }
}
