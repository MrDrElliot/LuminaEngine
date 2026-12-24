#include <gtest/gtest.h>
#include "Tools/UI/ImGui/Widgets/TreeListView.h"

using namespace Lumina;

namespace
{
    struct FSelectionLog
    {
        TVector<int32> Selected;
        int32 LastReported = -1;
    };

    // Mirrors the outliner, which replaces its selection on a clearing report and toggles otherwise.
    FTreeListViewContext MakeContext(FSelectionLog& Log)
    {
        FTreeListViewContext Context;
        Context.bAllowRangeSelect = true;
        Context.ItemSelectedFunction = [&Log](FTreeListView&, FTreeNodeID Item, bool bShouldClear)
        {
            if (bShouldClear)
            {
                Log.Selected.Reset();
            }
            if (!Item.IsValid())
            {
                return;
            }
            if (const int32 Found = Log.Selected.Find(Item.Index); Found != Constants::kIndexNone)
            {
                Log.Selected.RemoveAt(Found);
            }
            else
            {
                Log.Selected.Add(Item.Index);
            }
            Log.LastReported = Item.Index;
        };
        return Context;
    }

    TVector<FTreeNodeID> MakeRows(FTreeListView& Tree, int32 Count)
    {
        TVector<FTreeNodeID> Rows;
        for (int32 i = 0; i < Count; ++i)
        {
            Rows.Add(Tree.CreateNode(InvalidTreeNode, "Row", (uint64)(i + 1)));
        }
        return Rows;
    }

    TVector<int32> SelectedRows(FTreeListView& Tree, const TVector<FTreeNodeID>& Rows)
    {
        TVector<int32> Out;
        for (int32 i = 0; i < Rows.Num(); ++i)
        {
            if (Tree.Get<FTreeNodeState>(Rows[i]).bSelected)
            {
                Out.Add(i);
            }
        }
        return Out;
    }
}

TEST(TreeListViewSelection, ShiftClickSelectsTheRunFromTheLastPlainClick)
{
    FTreeListView Tree;
    FSelectionLog Log;
    const FTreeListViewContext Context = MakeContext(Log);
    const TVector<FTreeNodeID> Rows = MakeRows(Tree, 5);

    Tree.ClickRow(Rows[1], false, false, Context);
    Tree.ClickRow(Rows[3], true, false, Context);

    EXPECT_EQ(SelectedRows(Tree, Rows), (TVector<int32>{ 1, 2, 3 }));
    EXPECT_EQ(Log.Selected.Num(), 3);
    EXPECT_EQ(Log.LastReported, Rows[3].Index) << "the clicked row is the one the details panel ends on";
}

// The viewport or an undo selects by writing row state, and the first shift-click used to act as a plain click.
TEST(TreeListViewSelection, ShiftClickRangesFromASelectionMadeElsewhere)
{
    FTreeListView Tree;
    FSelectionLog Log;
    const FTreeListViewContext Context = MakeContext(Log);
    const TVector<FTreeNodeID> Rows = MakeRows(Tree, 5);

    Tree.Get<FTreeNodeState>(Rows[4]).bSelected = true;
    Log.Selected = { Rows[4].Index };

    Tree.ClickRow(Rows[1], true, false, Context);

    EXPECT_EQ(SelectedRows(Tree, Rows), (TVector<int32>{ 1, 2, 3, 4 }));
    EXPECT_EQ(Log.Selected.Num(), 4);
    EXPECT_EQ(Log.LastReported, Rows[1].Index);
}

// A rebuild recreates every row, which used to drop the anchor.
TEST(TreeListViewSelection, ShiftClickSurvivesARebuild)
{
    FTreeListView Tree;
    FSelectionLog Log;
    const FTreeListViewContext Context = MakeContext(Log);
    TVector<FTreeNodeID> Rows = MakeRows(Tree, 5);

    Tree.ClickRow(Rows[0], false, false, Context);
    Tree.ClearTree();
    Rows = MakeRows(Tree, 5);
    Tree.Get<FTreeNodeState>(Rows[0]).bSelected = true;

    Tree.ClickRow(Rows[2], true, false, Context);
    EXPECT_EQ(SelectedRows(Tree, Rows), (TVector<int32>{ 0, 1, 2 }));
}

TEST(TreeListViewSelection, CtrlShiftExtendsWithoutDroppingTheRest)
{
    FTreeListView Tree;
    FSelectionLog Log;
    const FTreeListViewContext Context = MakeContext(Log);
    const TVector<FTreeNodeID> Rows = MakeRows(Tree, 6);

    Tree.ClickRow(Rows[0], false, false, Context);
    Tree.ClickRow(Rows[3], false, true, Context);
    Tree.ClickRow(Rows[5], true, true, Context);

    EXPECT_EQ(SelectedRows(Tree, Rows), (TVector<int32>{ 0, 3, 4, 5 }));
    EXPECT_EQ(Log.Selected.Num(), 4) << "rows already selected are not reported again, which would toggle them off";
}

namespace
{
    // Two parents with two lazily built children each, all hashed apart but labeled alike.
    struct FLazyTree
    {
        FTreeListView           Tree;
        FTreeListViewContext    Context;
        TVector<FTreeNodeID>    Parents;
        THashSet<int32>         Matches;

        FLazyTree()
        {
            Context.RebuildTreeFunction = [this](FTreeListView& Rows)
            {
                Parents.Reset();
                for (uint64 Hash = 1; Hash <= 2; ++Hash)
                {
                    Parents.Add(Rows.CreateNode(InvalidTreeNode, "Enemy", Hash));
                    Rows.MarkHasLazyChildren(Parents.Last());
                }
            };
            Context.BuildChildrenFunction = [](FTreeListView& Rows, FTreeNodeID Parent)
            {
                Rows.CreateNode(Parent, "Arm");
                Rows.CreateNode(Parent, "Leg");
            };
            Context.FilterFunction = [this](FTreeListView&, FTreeNodeID Row) { return Matches.Contains(Row.Index); };
            Context.bFilterActive = false;
            Context.bAllowRangeSelect = true;
            Tree.MarkTreeDirty();
            Tree.RebuildIfDirty(Context);
        }
    };
}

TEST(TreeListViewRows, OnlyTheRowThatWasOpenOpensAgain)
{
    FLazyTree Lazy;
    Lazy.Tree.ExpandNode(Lazy.Parents[1], Lazy.Context);
    ASSERT_EQ(Lazy.Tree.GetDisplayedRows(Lazy.Context).Num(), 4);

    Lazy.Tree.MarkTreeDirty();
    EXPECT_EQ(Lazy.Tree.GetDisplayedRows(Lazy.Context).Num(), 4);
    EXPECT_FALSE(Lazy.Tree.IsRowOpen(Lazy.Parents[0]));
    EXPECT_TRUE(Lazy.Tree.IsRowOpen(Lazy.Parents[1]));

    // Cleared twice, as switching worlds and then rebuilding does.
    Lazy.Tree.ClearTree();
    Lazy.Tree.MarkTreeDirty();
    EXPECT_EQ(Lazy.Tree.GetDisplayedRows(Lazy.Context).Num(), 4);
    EXPECT_TRUE(Lazy.Tree.IsRowOpen(Lazy.Parents[1]));
}

TEST(TreeListViewRows, AMatchIsShownBelowAClosedParentWithoutOpeningIt)
{
    FLazyTree Lazy;
    Lazy.Tree.BuildChildren(Lazy.Parents[0], Lazy.Context);
    const FTreeNodeID Leg = Lazy.Tree.GetChildNode(Lazy.Parents[0], 1);
    Lazy.Matches.Add(Leg.Index);

    Lazy.Context.bFilterActive = true;
    const TVector<FTreeNodeID> Shown = Lazy.Tree.GetDisplayedRows(Lazy.Context);
    ASSERT_EQ(Shown.Num(), 2);
    EXPECT_EQ(Shown[0], Lazy.Parents[0]);
    EXPECT_EQ(Shown[1], Leg);

    Lazy.Context.bFilterActive = false;
    EXPECT_EQ(Lazy.Tree.GetDisplayedRows(Lazy.Context).Num(), 2);
    EXPECT_FALSE(Lazy.Tree.IsRowOpen(Lazy.Parents[0])) << "searching must not change what is open";
}

TEST(TreeListViewRows, SortInPlacesRowsAmongSortedSiblings)
{
    FTreeListView Tree;
    const auto Label = [&Tree](FTreeNodeID Row) { return Tree.Get<FTreeNodeDisplay>(Row).DisplayName; };
    for (const char* Name : { "b", "d", "f" })
    {
        Tree.CreateNode(InvalidTreeNode, Name);
    }
    const FTreeNodeID E = Tree.CreateNode(InvalidTreeNode, "e");
    const FTreeNodeID A = Tree.CreateNode(InvalidTreeNode, "a");
    Tree.SortInChildren(InvalidTreeNode, { E, A, InvalidTreeNode, E }, [&](FTreeNodeID L, FTreeNodeID R) { return Label(L) < Label(R); });

    FString Order;
    for (int32 Index = 0; Index < Tree.NumChildNodes(InvalidTreeNode); ++Index)
    {
        Order += Label(Tree.GetChildNode(InvalidTreeNode, Index));
    }
    EXPECT_EQ(Order, FString("abdef"));
}

TEST(TreeListViewRows, ArrowsMoveTheSelectionAndOpenAndCloseRows)
{
    FLazyTree Lazy;
    Lazy.Tree.ClickRow(Lazy.Parents[0], false, false, Lazy.Context);
    const auto IsSelected = [&](FTreeNodeID Row) { return Lazy.Tree.Get<FTreeNodeState>(Row).bSelected; };

    EXPECT_TRUE(Lazy.Tree.NavigateRows(ImGuiKey_RightArrow, false, Lazy.Context));
    EXPECT_TRUE(Lazy.Tree.IsRowOpen(Lazy.Parents[0]));

    EXPECT_TRUE(Lazy.Tree.NavigateRows(ImGuiKey_DownArrow, false, Lazy.Context));
    const FTreeNodeID Arm = Lazy.Tree.GetChildNode(Lazy.Parents[0], 0);
    EXPECT_TRUE(IsSelected(Arm));
    EXPECT_FALSE(IsSelected(Lazy.Parents[0]));

    EXPECT_TRUE(Lazy.Tree.NavigateRows(ImGuiKey_DownArrow, true, Lazy.Context));
    EXPECT_TRUE(IsSelected(Arm)) << "shift extends rather than moves";
    EXPECT_TRUE(IsSelected(Lazy.Tree.GetChildNode(Lazy.Parents[0], 1)));

    Lazy.Tree.ClickRow(Arm, false, false, Lazy.Context);
    EXPECT_TRUE(Lazy.Tree.NavigateRows(ImGuiKey_LeftArrow, false, Lazy.Context));
    EXPECT_TRUE(IsSelected(Lazy.Parents[0]));
    EXPECT_TRUE(Lazy.Tree.NavigateRows(ImGuiKey_LeftArrow, false, Lazy.Context));
    EXPECT_FALSE(Lazy.Tree.IsRowOpen(Lazy.Parents[0]));
}

TEST(TreeListViewRows, DropsNearAnEdgeLandBesideTheRow)
{
    EXPECT_EQ(FTreeListView::DropZoneAt(100.0f, 120.0f, 102.0f, false), ETreeDropZone::Before);
    EXPECT_EQ(FTreeListView::DropZoneAt(100.0f, 120.0f, 110.0f, false), ETreeDropZone::Onto);
    EXPECT_EQ(FTreeListView::DropZoneAt(100.0f, 120.0f, 118.0f, false), ETreeDropZone::After);
    EXPECT_EQ(FTreeListView::DropZoneAt(100.0f, 120.0f, 118.0f, true), ETreeDropZone::Onto);
}
