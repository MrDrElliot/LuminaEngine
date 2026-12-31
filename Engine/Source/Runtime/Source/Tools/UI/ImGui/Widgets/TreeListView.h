#pragma once
#include "imgui.h"
#include "Containers/Vector.h"
#include "Containers/Name.h"
#include "Containers/Function.h"
#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "Core/Threading/Atomic.h"

namespace Lumina
{
    class FTreeListView;

    struct RUNTIME_API FTreeNodeID
    {
        int32 Index = -1;

        FORCEINLINE bool IsValid() const { return Index >= 0; }
        FORCEINLINE bool operator==(const FTreeNodeID& Other) const { return Index == Other.Index; }
        FORCEINLINE bool operator!=(const FTreeNodeID& Other) const { return Index != Other.Index; }
    };

    inline constexpr FTreeNodeID InvalidTreeNode{};

    struct RUNTIME_API FTreeNodeDisplay
    {
        FString             DisplayName;

        // Follows the name fainter, while there is room.
        FString             DetailText;
        FString             TooltipText;
        FString             TooltipTitle;
        FString             TooltipSubtitle;

        // A problem with the row, drawn in the warning color and shown by a toggle that has no tooltip of its own.
        FString             TooltipNotice;
        FString             TooltipChipHeader;
        TVector<FString>    TooltipChips;

        ImVec4          DisplayColor = ImVec4(0.725f, 0.725f, 0.725f, 1.0f);

        FString         IconText;
        ImVec4          IconColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

        // How many children a closed row says it holds, or negative to count the rows built so far.
        int32           ChildCount = -1;

		uint8		    bAllowRenaming:1 = false;
        uint8           bTooltipBuilt:1 = false;
    };

    struct RUNTIME_API FTreeNodeState
    {
        uint8 bExpanded:1       = false;
        uint8 bSelected:1       = false;
        uint8 bDimmed:1         = false;

        // One bit per entry of FTreeListViewContext::Toggles. An inherited one is off through an ancestor rather than on this row.
        uint8 ShownToggles          = 0;
        uint8 OffToggles            = 0;
        uint8 InheritedOffToggles   = 0;
    };

    // A button at the end of every row that shows it, whose owner flips the state and reports it back through PrepareRowFunction.
    struct RUNTIME_API FTreeRowToggle
    {
        const char* IconOn = "";
        const char* IconOff = "";
        const char* Tooltip = "";

        // Left out of a row that is neither hovered, selected nor off, so rarely used toggles stay out of the way.
        bool        bQuiet = false;

        TFunction<void(FTreeListView&, FTreeNodeID)> ClickedFunction;
    };

    // Where on a row a drag is held. Before and After are only offered by CanDropBesideFunction.
    enum class ETreeDropZone : uint8
    {
        Onto,
        Before,
        After,
    };

    struct RUNTIME_API FTreeListViewContext
    {
        /** Check if the item to draw passes a filter */
        TFunction<bool(FTreeListView&, FTreeNodeID)>                    FilterFunction;

        /** Callback to draw any context menus this item may want */
        TFunction<void(FTreeListView&, FTreeNodeID)>                    ItemContextMenuFunction;

        /** Called when a full rebuild of the widget tree is requested */
        TFunction<void(FTreeListView&)>                                 RebuildTreeFunction;

        /** Called when an item has been selected in the tree */
        TFunction<void(FTreeListView&, FTreeNodeID, bool)>              ItemSelectedFunction;

        /** Called when an item is double-clicked in the tree */
        TFunction<void(FTreeListView&, FTreeNodeID)>                    ItemDoubleClickedFunction;

        /** Called when we have a drag-drop operation on a target */
        TFunction<void(FTreeListView&, FTreeNodeID, ETreeDropZone)>     DragDropFunction;

        // Whether the current drag may land between this item and its neighbors, as well as on it.
        TFunction<bool(FTreeListView&, FTreeNodeID)>                    CanDropBesideFunction;

        /** Set drag drop payload */
        TFunction<void(FTreeListView&, FTreeNodeID)>                    SetDragDropFunction;

        /** Called when a key is pressed while hovering the tile item, return true to absorb. */
        TFunction<bool(FTreeListView&, FTreeNodeID, ImGuiKey)>          KeyPressedFunction;

        // Called for each item about to be drawn, and may not add or remove nodes.
        TFunction<void(FTreeListView&, FTreeNodeID)>                    PrepareRowFunction;

        // The buttons at the end of a row, left to right.
        TVector<FTreeRowToggle>                                         Toggles;

        /** Called when a tree item is hovered */
        TFunction<void(FTreeListView&, FTreeNodeID)>                    HoveredFunction;

        /** Called when an item is being renamed */
        TFunction<void(FTreeListView&, FTreeNodeID, FStringView)>       RenameFunction;

        // Called once on first expand of a lazy node and must be idempotent since explicit CreateNode doesn't mark it built.
        TFunction<void(FTreeListView&, FTreeNodeID)>                    BuildChildrenFunction;

        // Shift-click selects the whole run of rows from the last plainly-clicked one to the clicked one.
        bool                                                            bAllowRangeSelect = false;

        // Cleared by an owner whose filter would pass every row, so Draw skips the filter pass.
        bool                                                            bFilterActive = true;

        // Set by an owner that knows when its filter's answers change, so rows are only filtered again once this moves. Zero filters every frame.
        uint64                                                          FilterVersion = 0;

        // Horizontal shift per tree depth, and deep hierarchies in narrow popups want it tighter.
        float                                                           IndentPerDepth = 21.0f;
    };

    // Hierarchical list over a flat node pool, and Get and EmplaceUserData refs invalidate on mutation.
    class RUNTIME_API FTreeListView
    {
    public:

        FTreeListView() = default;
        ~FTreeListView();
        LE_NO_COPYMOVE(FTreeListView);

        void Draw(const FTreeListViewContext& Context);

        // Runs a pending rebuild now rather than in the next Draw, for an owner that has to add to the rows first.
        void RebuildIfDirty(const FTreeListViewContext& Context);

        // Tree mutation
        FTreeNodeID CreateNode(FTreeNodeID Parent, FStringView Name, uint64 Hash = 0);
        void RemoveNode(FTreeNodeID Handle);
        // Rebuilds each affected sibling list once, since removing one at a time scans a big folder per row.
        void RemoveNodes(const TVector<FTreeNodeID>& Handles);

        // Rows created after it open if their hash was open before it.
        void ClearTree();

        // Moves Added, all children of Parent, to where Less puts them among siblings that are already in order.
        void SortInChildren(FTreeNodeID Parent, const TVector<FTreeNodeID>& Added, TFunctionRef<bool(FTreeNodeID, FTreeNodeID)> Less);

        // The hash of every open row, kept through a rebuild and including rows below a closed parent that are not built yet.
        const THashSet<uint64>& GatherExpandedHashes();

        // Opens each row created from here on whose hash is in Hashes.
        void SetExpandedHashes(THashSet<uint64> Hashes) { ExpandedHashes = Move(Hashes); }

        // Dirty state
        void MarkTreeDirty() { bDirty = true; }
        NODISCARD bool IsDirty() const { return bDirty; }

        /** Force the visible-row cache to rebuild on next Draw. Call after batched mutations. */
        void InvalidateVisibleList() { bVisibleListDirty = true; }

        // Defers child creation to BuildChildrenFunction on first expand.
        void MarkHasLazyChildren(FTreeNodeID Handle, bool bHasLazy = true);

        // Creates a lazy node's children without opening it.
        void BuildChildren(FTreeNodeID Handle, const FTreeListViewContext& Context);

        // Expands Handle after materializing its lazy children, so a path can be walked open.
        void ExpandNode(FTreeNodeID Handle, const FTreeListViewContext& Context);

        // Turns Handle's label into a text field holding its name.
        void BeginRename(FTreeNodeID Handle);

        // Scrolls to Handle next Draw and expands its ancestors, which must already be materialized (see ExpandNode).
        void RequestScrollToNode(FTreeNodeID Handle);

        NODISCARD bool IsValid(FTreeNodeID Handle) const;
        NODISCARD int32 NumNodes() const { return AliveCount; }

        // Parent node of Handle, or InvalidTreeNode if it's a root or invalid.
        NODISCARD FTreeNodeID GetParentNode(FTreeNodeID Handle) const;

        // Child enumeration, and InvalidTreeNode walks the roots.
        NODISCARD int32 NumChildNodes(FTreeNodeID Handle) const;
        NODISCARD FTreeNodeID GetChildNode(FTreeNodeID Handle, int32 ChildIndex) const;

        // Sole selection without firing ItemSelectedFunction, for reveals where the caller already applied its effects.
        void SetSelectionSilent(FTreeNodeID Handle);

        // What a click on Row selects, apart from the ImGui input that detected it.
        void ClickRow(FTreeNodeID Row, bool bShift, bool bCtrl, const FTreeListViewContext& Context);

        // What an arrow, Home or End does to the selection and the open rows. False when the key means nothing here.
        bool NavigateRows(ImGuiKey Key, bool bShift, const FTreeListViewContext& Context);

        // The rows on display, top to bottom, as the next Draw would show them.
        NODISCARD TVector<FTreeNodeID> GetDisplayedRows(const FTreeListViewContext& Context);

        // Whether Handle shows its children, which a filter decides for itself without touching FTreeNodeState::bExpanded.
        NODISCARD bool IsRowOpen(FTreeNodeID Handle) const { return IsValid(Handle) && IsNodeOpen(Nodes[Handle.Index]); }

        // The outer quarters of a row are the gaps beside it, except below an open row, where its first child comes next.
        NODISCARD static ETreeDropZone DropZoneAt(float RowTop, float RowBottom, float Y, bool bRowOpen);

        // Accepts FTreeNodeState, FTreeNodeDisplay, or the type installed via EmplaceUserData.
        template<typename T>
        T& Get(FTreeNodeID Handle)
        {
            FNode& Node = Nodes[Handle.Index];
            if constexpr (std::is_same_v<T, FTreeNodeState>)
            {
                return Node.State;
            }
            else if constexpr (std::is_same_v<T, FTreeNodeDisplay>)
            {
                return Node.Display;
            }
            else
            {
                return *static_cast<T*>(Node.UserData);
            }
        }

        template<typename T, typename ... TArgs>
        T& EmplaceUserData(FTreeNodeID Handle, TArgs&&... Args)
        {
            FNode& Node = Nodes[Handle.Index];
            if (Node.UserData != nullptr && Node.UserDataDeleter != nullptr)
            {
                Node.UserDataDeleter(Node.UserData);
            }
            T* NewData = new T(std::forward<TArgs>(Args)...);
            Node.UserData = NewData;
            Node.UserDataDeleter = [](void* Ptr) { delete static_cast<T*>(Ptr); };
            return *NewData;
        }

    private:

        struct FNode
        {
            int32                       ParentIdx = -1;
            TVector<int32>              Children;
            int32                       Depth = 0;
            uint64                      Hash = 0;

            // The last of Children on display, which ends the connector line.
            int32                       LastShownChild = -1;

            FTreeNodeState              State;
            FTreeNodeDisplay            Display;

            void*                       UserData = nullptr;
            void                        (*UserDataDeleter)(void*) = nullptr;

            uint8                       bAlive:1 = false;
            uint8                       bChildrenBuilt:1 = false;
            uint8                       bHasLazyChildren:1 = false;
            uint8                       bPendingRemoval:1 = false;
            uint8                       bFilterMatch:1 = false;
            uint8                       bMatchBelow:1 = false;

            // Opened or closed by hand while filtering, against what the filter chose.
            uint8                       bFilterToggled:1 = false;
        };

        void DestroyNodeData(int32 Idx);
        void RebuildTreeNow(const FTreeListViewContext& Context);
        void RefreshVisibleList(const FTreeListViewContext& Context);
        void MarkFilterMatches(const FTreeListViewContext& Context);

        // bShowUnmatched keeps rows the filter turned down, for the children of a match opened by hand.
        void AppendVisibleSubtree(int32 NodeIdx, const FTreeListViewContext& Context, bool bShowUnmatched);

        NODISCARD bool IsNodeOpen(const FNode& Node) const { return bFiltered ? Node.bMatchBelow != Node.bFilterToggled : Node.State.bExpanded; }
        void SetNodeOpen(int32 NodeIdx, bool bOpen, const FTreeListViewContext& Context);

        void HandleKeyboard(const FTreeListViewContext& Context);
        void DrawRenameField(int32 NodeIdx, const ImVec2& Position, float Width, const FTreeListViewContext& Context);

        // The row the arrow keys move from, or -1 when nothing displayed is selected.
        NODISCARD int32 FindCursorRow() const;
        void DrawSingleRow(int32 NodeIdx, const FTreeListViewContext& Context);
        void EnsureChildrenBuilt(int32 NodeIdx, const FTreeListViewContext& Context);
        void SetSelection(FTreeNodeID Item, const FTreeListViewContext& Context, bool bShouldClear);
        // Selects the displayed rows from FromRow to ToRow inclusive, in that order, reporting each newly selected row.
        void SelectRange(int32 FromRow, int32 ToRow, const FTreeListViewContext& Context, bool bShouldClear);
        NODISCARD int32 FindRangeAnchorRow(int32 TargetRow) const;
        bool HandleKeyPressed(const FTreeListViewContext& Context, FTreeNodeID Item, ImGuiKey Key);
        void ClearSelections(const FTreeListViewContext& Context);

        int32 AllocNode();
        void RemoveSubtree(int32 RootIdx);
        void UnlinkFromParent(int32 Idx);
        void RecomputeDepthsRecursive(int32 NodeIdx, int32 Depth);

    private:

        TVector<FNode>      Nodes;
        TVector<int32>      FreeList;
        TVector<int32>      Roots;

        TVector<int32>      VisibleList;     // depth-first list of currently visible row indices

        // Node a shift-click ranges from, the last one clicked without shift, or -1.
        int32               SelectionAnchor = -1;

        // Node last clicked or reached with the keyboard, or -1.
        int32               SelectionCursor = -1;
        int32               AliveCount = 0;

        // Node to scroll to next Draw, or -1, resolved once the visible list is rebuilt.
        int32               PendingScrollNode = -1;

        // Node whose label is a text field, or -1.
        int32               RenamingNode = -1;
        FString             EditLabel;

        THashSet<uint64>    ExpandedHashes;

        uint64              AppliedFilterVersion = 0;

        // Bumped on every node create or destroy so Draw can stop the frame when a row callback restructures the tree.
        uint32              StructureVersion = 0;

        bool                bVisibleListDirty = true;

        // VisibleList holds what passed a filter rather than what is expanded.
        bool                bFiltered = false;

        // VisibleList is being walked, so it may not be rebuilt.
        bool                bDrawing = false;
        bool                bFocusRenameField = false;
        bool                bScrollCentersRow = false;
        bool                bDirty = false;
        TAtomic<bool>       bRebuilding = false;
    };
}
