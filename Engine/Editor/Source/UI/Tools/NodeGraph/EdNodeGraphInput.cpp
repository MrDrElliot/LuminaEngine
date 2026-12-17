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
    void CEdNodeGraph::HandleCanvasRequests(const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links)
    {
        if (const uint32 HoveredPinID = Editor.GetHoveredPin())
        {
            if (FEdNodeGraphPin* HoveredPin = FindPinByGUID(HoveredPinID))
            {
                ImGui::BeginTooltip();
                DrawPinTooltip(HoveredPin);
                ImGui::EndTooltip();
            }
        }
        else if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* HoveredLink = NodeGraphPrivate::FindLink(Links, Editor.GetHoveredLink()))
        {
            DrawLinkTooltip(HoveredLink->Key, HoveredLink->Value);
        }

        if (!Editor.GetTooltip().IsEmpty())
        {
            ImGui::SetTooltip("%s", *Editor.GetTooltip());
        }

        const FGraphContextRequest& Context = Editor.GetContextRequest();
        switch (Context.Item)
        {
            case EGraphItem::Node:
            {
                ContextMenuNodeID = (int64)Context.ID;
                ImGui::OpenPopup("Node Context Menu");
                break;
            }
            case EGraphItem::Pin:
            {
                ContextMenuPinID = (uint32)Context.ID;
                ImGui::OpenPopup("Pin Context Menu");
                break;
            }
            case EGraphItem::Link:
            {
                ContextMenuLinkID = Context.ID;
                ImGui::OpenPopup("Link Context Menu");
                break;
            }
            case EGraphItem::ZipTie:
            {
                ContextMenuTieID = (uint32)Context.ID;
                ImGui::OpenPopup("Zip Tie Context Menu");
                break;
            }
            case EGraphItem::Background:
            {
                PendingSourcePin = nullptr;
                ActionMenu.Reset();
                ImGui::OpenPopup("Create New Node");
                break;
            }
            default:
                break;
        }

        // Double-clicking a comment edits its title, and any other node descends into its sub-graph if it has one.
        if (CEdGraphNode* DoubleClicked = FindNode(Editor.GetDoubleClickedNode()))
        {
            if (DoubleClicked->IsCommentNode())
            {
                BeginRenameNode(DoubleClicked);
            }
            else if (NodeDoubleClickedCallback)
            {
                NodeDoubleClickedCallback(DoubleClicked);
            }
        }

        if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* DoubleClickedLink = NodeGraphPrivate::FindLink(Links, Editor.GetDoubleClickedLink()))
        {
            if (GetRerouteNodeClass() != nullptr)
            {
                SetPendingEditLabel("Insert Reroute");
                InsertRerouteOnLink(DoubleClickedLink->Value, DoubleClickedLink->Key, Editor.ScreenToCanvas(ImGui::GetMousePos()));
            }
        }

        if (FEdNodeGraphPin* Pin = Editor.GetBreakLinksPin() != 0 ? FindPinByGUID(Editor.GetBreakLinksPin()) : nullptr)
        {
            SetPendingEditLabel("Break Links");
            BreakPinLinks(Pin);
        }

        if (const auto* Link = NodeGraphPrivate::FindLink(Links, Editor.GetBreakLink()))
        {
            SetPendingEditLabel("Break Link");
            BreakLink(Link->Key, Link->Value);
        }

        HandleLinkDrag();
        HandleStroke(Links);
        HandleSplice(Links);

        // A letter or digit held while clicking empty canvas drops that node there; the key is the modifier, the click the trigger.
        ImVec2 ClickPos;
        if (Editor.GetBackgroundClick(ClickPos))
        {
            for (int32 Key = ImGuiKey_A; Key <= ImGuiKey_Z; ++Key)
            {
                if (ImGui::IsKeyDown((ImGuiKey)Key))
                {
                    HandleQuickPlace((char)('A' + (Key - ImGuiKey_A)), ClickPos);
                    break;
                }
            }

            for (int32 Digit = 0; Digit <= 9; ++Digit)
            {
                if (ImGui::IsKeyDown((ImGuiKey)(ImGuiKey_0 + Digit)))
                {
                    HandleQuickPlace(Digit, ClickPos);
                    break;
                }
            }
        }

        if (Editor.WasShortcutPressed(EGraphShortcut::Copy) || Editor.WasShortcutPressed(EGraphShortcut::Cut))
        {
            CopyToClipboard({});
        }

        if (Editor.WasShortcutPressed(EGraphShortcut::Cut) || Editor.WasShortcutPressed(EGraphShortcut::Delete))
        {
            DeleteSelection(Links);
        }

        if (Editor.WasShortcutPressed(EGraphShortcut::Paste))
        {
            PasteText({}, Editor.ScreenToCanvas(ImGui::GetMousePos()));
        }

        if (Editor.WasShortcutPressed(EGraphShortcut::Duplicate))
        {
            // Leaves the system clipboard alone, so a copied set survives a duplicate.
            TVector<CEdGraphNode*> DuplicateNodes;
            ImVec2 DuplicatePivot;
            CollectSelectedNodesForClone(DuplicateNodes, DuplicatePivot);

            Editor.ClearSelection();
            SetPendingEditLabel("Duplicate Nodes");
            CloneNodes(DuplicateNodes, Editor.ScreenToCanvas(ImGui::GetMousePos()) - DuplicatePivot);
        }

        // Shift and a letter, since keyboard nav is enabled app-wide and ImGui eats the arrows.
        if (!ImGui::IsAnyItemActive() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
            && ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt)
        {
            struct FAlignHotkey { ImGuiKey Key; ENodeAlignment Mode; };
            static constexpr FAlignHotkey Hotkeys[] =
            {
                { ImGuiKey_A, ENodeAlignment::Left    },
                { ImGuiKey_D, ENodeAlignment::Right   },
                { ImGuiKey_W, ENodeAlignment::Top     },
                { ImGuiKey_S, ENodeAlignment::Bottom  },
                { ImGuiKey_X, ENodeAlignment::CenterX },
                { ImGuiKey_Y, ENodeAlignment::CenterY },
            };

            for (const FAlignHotkey& Hotkey : Hotkeys)
            {
                if (ImGui::IsKeyPressed(Hotkey.Key, false))
                {
                    AlignSelectedNodes(Hotkey.Mode);
                    break;
                }
            }
        }

        HandleRenameShortcut();
        HandleCommentShortcut();
        HandleGraphHotkeys();
    }

    bool CEdNodeGraph::FindSplicePins(const FGraphSplice& Splice, const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links,
                                      FEdNodeGraphPin*& OutInput, FEdNodeGraphPin*& OutOutput) const
    {
        const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* Link = NodeGraphPrivate::FindLink(Links, Splice.LinkID);
        CEdGraphNode* Node = FindNode(Splice.NodeID);
        if (Link == nullptr || Node == nullptr)
        {
            return false;
        }

        OutInput  = FindAutoConnectPin(Node, Link->Value);
        OutOutput = FindAutoConnectPin(Node, Link->Key);
        return OutInput != nullptr && OutOutput != nullptr && !OutInput->HasConnection();
    }

    void CEdNodeGraph::HandleSplice(const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links)
    {
        FEdNodeGraphPin* NodeInput  = nullptr;
        FEdNodeGraphPin* NodeOutput = nullptr;
        if (const FGraphSplice* Candidate = Editor.GetSpliceCandidate())
        {
            Editor.AcceptSplice(FindSplicePins(*Candidate, Links, NodeInput, NodeOutput));
        }

        const FGraphSplice* Drop = Editor.GetSpliceDrop();
        if (Drop == nullptr || !FindSplicePins(*Drop, Links, NodeInput, NodeOutput))
        {
            return;
        }

        const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* Link = NodeGraphPrivate::FindLink(Links, Drop->LinkID);
        FEdNodeGraphPin* WireInput  = Link->Key;
        FEdNodeGraphPin* WireOutput = Link->Value;

        SetPendingEditLabel("Insert Node");
        BreakLink(WireInput, WireOutput);
        ConnectPins(WireOutput, NodeInput);
        ConnectPins(NodeOutput, WireInput);
    }

    void CEdNodeGraph::HandleGraphHotkeys()
    {
        const ImGuiIO& IO = ImGui::GetIO();
        if (ImGui::IsAnyItemActive() || IO.WantTextInput || !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        {
            return;
        }

        if (IO.KeyCtrl && !IO.KeyShift && ImGui::IsKeyPressed(ImGuiKey_F, false))
        {
            bOpenFind = true;
        }

        if (!IO.KeyCtrl && !IO.KeyShift && !IO.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Q, false))
        {
            StraightenSelection();
        }

        for (int32 Slot = 1; Slot <= 9 && (IO.KeyCtrl || IO.KeyShift); ++Slot)
        {
            if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_0 + Slot), false))
            {
                if (IO.KeyCtrl)
                {
                    SetBookmark(Slot);
                }
                else
                {
                    RecallBookmark(Slot);
                }
            }
        }
    }

    void CEdNodeGraph::SetBookmark(int32 Slot)
    {
        ImVec2 Center;
        float  Zoom = 1.0f;
        Editor.GetView(Center, Zoom);

        SGraphBookmark* Existing = Bookmarks.FindByPredicate([Slot](const SGraphBookmark& Bookmark) { return Bookmark.Slot == Slot; });
        SGraphBookmark& Bookmark = Existing != nullptr ? *Existing : Bookmarks.EmplaceGetRef();
        Bookmark.Slot = Slot;
        Bookmark.X    = Center.x;
        Bookmark.Y    = Center.y;
        Bookmark.Zoom = Zoom;

        SetPendingEditLabel("Set Bookmark");
        NotifyCosmeticChange();
        ImGuiX::Notifications::NotifyInfo("Bookmark {0} set. Shift+{0} comes back here.", Slot);
    }

    void CEdNodeGraph::RecallBookmark(int32 Slot)
    {
        auto Existing = Algo::FindIf(Bookmarks, [Slot](const SGraphBookmark& Bookmark) { return Bookmark.Slot == Slot; });
        if (Existing == Bookmarks.end())
        {
            ImGuiX::Notifications::NotifyInfo("Nothing on bookmark {0} yet. Ctrl+{0} saves the current view there.", Slot);
            return;
        }
        Editor.NavigateToView(ImVec2(Existing->X, Existing->Y), Existing->Zoom, 0.25f);
    }

    void CEdNodeGraph::DrawFindPopup()
    {
        constexpr int32 MaxResults           = 12;
        constexpr int32 DisplayNamePenalty   = 50;

        if (bOpenFind)
        {
            bOpenFind     = false;
            FindQuery[0]  = '\0';
            FindSelection = 0;
            const ImVec2 WindowPos  = ImGui::GetWindowPos();
            const ImVec2 WindowSize = ImGui::GetWindowSize();
            ImGui::SetNextWindowPos(ImVec2(WindowPos.x + WindowSize.x * 0.5f, WindowPos.y + ImGui::GetFontSize() * 2.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
            ImGui::OpenPopup("Find Node");
        }

        if (!ImGui::BeginPopup("Find Node"))
        {
            return;
        }

        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22.0f);
        const bool bSubmitted = ImGui::InputTextWithHint("##Find", LE_ICON_MAGNIFY " Find a node by title or type", FindQuery, sizeof(FindQuery), ImGuiInputTextFlags_EnterReturnsTrue);

        struct FMatch
        {
            CEdGraphNode* Node;
            FString       Title;
            int32         Score;
        };

        TVector<FMatch>  Matches;
        TVector<uint16>  Indices;
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Nodes)
        {
            CEdGraphNode* Node = NodeRef.Get();
            if (Node == nullptr || Node->IsRerouteNode())
            {
                continue;
            }

            int32 Score = 0;
            FString Title = Node->GetNodeTitleText();
            if (FindQuery[0] == '\0' || FuzzyMatch(FindQuery, *Title, Score, Indices))
            {
                Matches.Emplace(Node, Move(Title), Score);
            }
            else if (FuzzyMatch(FindQuery, *FString(Node->GetNodeDisplayName()), Score, Indices))
            {
                Matches.Emplace(Node, Move(Title), Score - DisplayNamePenalty);
            }
        }
        Algo::StableSort(Matches, [](const FMatch& A, const FMatch& B) { return A.Score > B.Score; });

        const int32 Shown = Math::Min(Matches.Num(), MaxResults);
        FindSelection += ImGui::IsKeyPressed(ImGuiKey_DownArrow, true) ? 1 : 0;
        FindSelection -= ImGui::IsKeyPressed(ImGuiKey_UpArrow, true) ? 1 : 0;
        FindSelection  = Shown > 0 ? Math::Clamp(FindSelection, 0, Shown - 1) : 0;

        CEdGraphNode* Chosen = bSubmitted && Shown > 0 ? Matches[FindSelection].Node : nullptr;

        // The arrows move this highlight, so keyboard nav must not pull focus off the search field onto a row.
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        for (int32 Index = 0; Index < Shown; ++Index)
        {
            const FMatch& Match = Matches[Index];
            ImGui::PushID(Match.Node);
            if (ImGui::Selectable(*Match.Title, Index == FindSelection))
            {
                Chosen = Match.Node;
            }
            const FStringView TypeName = Match.Node->GetNodeDisplayName();
            if (Match.Title != TypeName)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("%.*s", TypeName.Len(), TypeName.GetData());
            }
            ImGui::PopID();
        }
        ImGui::PopItemFlag();
        if (Shown == 0)
        {
            ImGui::TextDisabled("No node matches.");
        }

        if (Chosen != nullptr)
        {
            FocusNode(Chosen);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void CEdNodeGraph::DrawGeneratedCodePopup()
    {
        if (bOpenCodeView)
        {
            bOpenCodeView = false;
            ImGui::OpenPopup("Generated Code");
        }

        CEdGraphNode* Node = CodeViewNodeID != 0 ? FindNode(CodeViewNodeID) : nullptr;
        FString Code;
        if (Node == nullptr || !GetNodeGeneratedCode(Node, Code))
        {
            CodeViewNodeID = 0;
            return;
        }

        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 36.0f, 0.0f), ImGuiCond_Appearing);
        if (!ImGui::BeginPopup("Generated Code"))
        {
            CodeViewNodeID = 0;
            return;
        }

        ImGui::TextDisabled("%s", *Node->GetNodeTitleText());
        ImGui::SameLine();
        if (ImGui::SmallButton(LE_ICON_CONTENT_COPY " Copy"))
        {
            ImGui::SetClipboardText(*Code);
        }
        ImGui::Separator();

        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Mono);
        const float Lines  = (float)(Algo::Count(Code, '\n') + 1);
        const float Height = Math::Min(ImGui::GetTextLineHeightWithSpacing() * Lines, ImGui::GetFontSize() * 24.0f);
        ImGui::BeginChild("##Code", ImVec2(0.0f, Height), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(*Code);
        ImGui::EndChild();
        ImGuiX::Font::PopFont();
        ImGui::EndPopup();
    }

    void CEdNodeGraph::HandleLinkDrag()
    {
        const FGraphLinkDrag* Drag = Editor.GetLinkDrag();
        if (Drag == nullptr)
        {
            return;
        }

        FEdNodeGraphPin* FromPin = FindPinByGUID(Drag->FromPin);
        if (FromPin == nullptr || FromPin->IsDisabled())
        {
            Editor.RejectLinkDrag();
            return;
        }

        if (Drag->bMoveLinks)
        {
            FEdNodeGraphPin* Target = Drag->ToPin != 0 ? FindPinByGUID(Drag->ToPin) : nullptr;
            const TVector<FEdNodeGraphPin*> Moving = FromPin->GetConnections();
            const FEdGraphSchema& Schema = GetSchema();
            const bool bValid = Target != nullptr && Target->bInputPin == FromPin->bInputPin && !Target->IsDisabled()
                && Algo::AllOf(Moving, [&](FEdNodeGraphPin* Other)
                {
                    return Target->bInputPin ? Schema.CanCreateConnection(Other, Target) : Schema.CanCreateConnection(Target, Other);
                });

            if (Drag->ToPin != 0 && !bValid)
            {
                Editor.RejectLinkDrag();
            }

            if (Drag->bDropped && bValid)
            {
                SetPendingEditLabel("Move Wires");
                for (FEdNodeGraphPin* Other : Moving)
                {
                    BreakLink(FromPin, Other);
                    if (Target->bInputPin)
                    {
                        ConnectPins(Other, Target);
                    }
                    else
                    {
                        ConnectPins(Target, Other);
                    }
                }
            }
            return;
        }

        // Dropped on a node rather than a pin, the wire goes to the first pin there that takes it.
        FEdNodeGraphPin* ToPin = Drag->ToPin != 0 ? FindPinByGUID(Drag->ToPin) : nullptr;
        if (ToPin == nullptr && Drag->ToNode != 0)
        {
            CEdGraphNode* TargetNode = FindNode(Drag->ToNode);
            if (TargetNode != nullptr && TargetNode != FromPin->GetOwningNode())
            {
                ToPin = FindAutoConnectPin(TargetNode, FromPin);
            }
        }

        FEdNodeGraphPin* Output = FromPin->bInputPin ? ToPin : FromPin;
        FEdNodeGraphPin* Input  = FromPin->bInputPin ? FromPin : ToPin;
        const bool bOverTarget = Drag->ToPin != 0 || Drag->ToNode != 0;
        FString Refusal;
        const bool bValid = Output != nullptr && Input != nullptr && !Output->bInputPin && Input->bInputPin
            && !Output->IsDisabled() && !Input->IsDisabled() && GetSchema().CanCreateConnection(Output, Input, &Refusal);

        if (bOverTarget && !bValid)
        {
            Editor.RejectLinkDrag();
            if (!Refusal.IsEmpty())
            {
                ImGui::SetTooltip("%s", *Refusal);
            }
        }

        if (!Drag->bDropped)
        {
            return;
        }

        if (bValid)
        {
            SetPendingEditLabel("Connect Pins");
            ConnectPins(Output, Input);
        }
        else if (!bOverTarget)
        {
            PendingSourcePin = FromPin;
            ActionMenu.Reset();
            ImGui::OpenPopup("Create New Node");
        }
    }

    void CEdNodeGraph::HandleStroke(const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links)
    {
        TVector<FGraphStrokeHit> Hits;
        const EGraphStroke Stroke = Editor.GetFinishedStroke(Hits);
        if (Stroke == EGraphStroke::None)
        {
            return;
        }

        TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>> Crossed;
        ImVec2 Center(0.0f, 0.0f);
        for (const FGraphStrokeHit& Hit : Hits)
        {
            if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* Link = NodeGraphPrivate::FindLink(Links, Hit.LinkID))
            {
                Crossed.Add(*Link);
                Center += Hit.Point;
            }
        }
        if (Crossed.IsEmpty())
        {
            return;
        }
        Center /= (float)Crossed.Num();

        switch (Stroke)
        {
            case EGraphStroke::Cut:
            {
                SetPendingEditLabel(Crossed.Num() == 1 ? FName("Cut Wire") : FName("Cut Wires"));
                for (const auto& [InputPin, OutputPin] : Crossed)
                {
                    BreakLink(InputPin, OutputPin);
                }
                break;
            }
            case EGraphStroke::Reroute:
            {
                if (GetRerouteNodeClass() == nullptr)
                {
                    ImGuiX::Notifications::NotifyWarning("This graph has no reroute nodes.");
                    break;
                }

                SetPendingEditLabel("Insert Reroutes");
                for (const FGraphStrokeHit& Hit : Hits)
                {
                    if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* Link = NodeGraphPrivate::FindLink(Links, Hit.LinkID))
                    {
                        InsertRerouteOnLink(Link->Value, Link->Key, Hit.Point);
                    }
                }
                break;
            }
            case EGraphStroke::ZipTie:
            {
                SetPendingEditLabel("Zip Tie Wires");
                AddZipTie(Crossed, Center);
                break;
            }
            default:
                break;
        }
    }

    void CEdNodeGraph::DeleteSelection(const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links)
    {
        // Wires go first, while every pin they name is still alive.
        for (uint64 LinkID : Editor.GetSelectedLinks())
        {
            if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* Link = NodeGraphPrivate::FindLink(Links, LinkID))
            {
                SetPendingEditLabel("Break Link");
                BreakLink(Link->Key, Link->Value);
            }
        }

        const TVector<uint64> Ties = Editor.GetSelectedZipTies();
        if (!Ties.IsEmpty())
        {
            SetPendingEditLabel("Remove Zip Tie");
            ZipTies.RemoveAll([&Ties](const SGraphZipTie& Tie) { return Algo::Contains(Ties, (uint64)Tie.ID); });
            NotifyCosmeticChange();
        }

        TVector<CEdGraphNode*> DeletedNodes;
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Nodes)
        {
            if (NodeRef.IsValid() && NodeRef->IsDeletable() && Editor.IsNodeSelected(NodeRef->GetNodeID()))
            {
                DeletedNodes.Add(NodeRef.Get());
            }
        }

        if (!DeletedNodes.IsEmpty())
        {
            SetPendingEditLabel(DeletedNodes.Num() == 1 ? FName("Delete Node") : FName("Delete Nodes"));
            RemoveNodes(DeletedNodes);
        }
    }

    void CEdNodeGraph::OpenNodeBodyPopup(CEdGraphNode* Node, const ImRect& CanvasRect)
    {
        BodyPopupNodeID     = Node->GetNodeID();
        BodyPopupRect       = CanvasRect;
        bBodyPopupRequested = true;
    }

    void CEdNodeGraph::DrawCanvasPopups(const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links)
    {
        const ImVec2 BodyPopupMin = Editor.CanvasToScreen(ImVec2(BodyPopupRect.Min.x, BodyPopupRect.Max.y));
        const ImVec2 BodyPopupMax = Editor.CanvasToScreen(BodyPopupRect.Max);
        if (bBodyPopupRequested)
        {
            bBodyPopupRequested = false;
            ImGui::OpenPopup("Node Body Popup");
            ImGui::SetNextWindowPos(BodyPopupMin);
        }
        // Set every frame, since the popup auto-sizes each frame and would shrink back to its text.
        ImGui::SetNextWindowSizeConstraints(ImVec2(BodyPopupMax.x - BodyPopupMin.x, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        if (ImGui::BeginPopup("Node Body Popup"))
        {
            if (CEdGraphNode* Node = FindNode(BodyPopupNodeID))
            {
                Node->DrawBodyPopup();
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("Create New Node"))
        {
            DrawGraphContextMenu();
            ImGui::EndPopup();
        }
        else
        {
            PendingSourcePin = nullptr;
        }

        DrawFindPopup();
        DrawGeneratedCodePopup();

        if (ImGui::BeginPopup("Node Context Menu"))
        {
            DrawNodeContextMenu(FindNode(ContextMenuNodeID));
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("Pin Context Menu"))
        {
            if (FEdNodeGraphPin* Pin = FindPinByGUID(ContextMenuPinID))
            {
                ImGui::TextDisabled("%s", Pin->GetPinName().IsEmpty() ? "Pin" : *Pin->GetPinName());
                ImGui::Separator();
                DrawPinContextMenu(Pin);
                if (ImGui::MenuItem(LE_ICON_LINK_OFF " Break Links", "Alt+Click", false, Pin->HasConnection()))
                {
                    SetPendingEditLabel("Break Links");
                    BreakPinLinks(Pin);
                }
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("Link Context Menu"))
        {
            const ImVec2 OpenedAt = Editor.ScreenToCanvas(ImGui::GetMousePosOnOpeningCurrentPopup());
            if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* Link = NodeGraphPrivate::FindLink(Links, ContextMenuLinkID))
            {
                if (ImGui::MenuItem(LE_ICON_LINK_OFF " Break Link", "Alt+Delete"))
                {
                    SetPendingEditLabel("Break Link");
                    BreakLink(Link->Key, Link->Value);
                }

                if (GetRerouteNodeClass() != nullptr && ImGui::MenuItem(LE_ICON_RAY_VERTEX " Insert Reroute", "Double-Click"))
                {
                    SetPendingEditLabel("Insert Reroute");
                    InsertRerouteOnLink(Link->Value, Link->Key, OpenedAt);
                }

                TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>> Selected;
                for (uint64 LinkID : Editor.GetSelectedLinks())
                {
                    if (const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* SelectedLink = NodeGraphPrivate::FindLink(Links, LinkID))
                    {
                        Selected.Add(*SelectedLink);
                    }
                }
                if (Selected.IsEmpty())
                {
                    Selected.Add(*Link);
                }

                if (ImGui::MenuItem(LE_ICON_CABLE_DATA " Zip Tie Selected Wires", "Alt+Right-Drag"))
                {
                    SetPendingEditLabel("Zip Tie Wires");
                    AddZipTie(Selected, OpenedAt);
                }
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("Zip Tie Context Menu"))
        {
            if (ImGui::MenuItem(LE_ICON_CONTENT_CUT " Remove Zip Tie", "Delete"))
            {
                SetPendingEditLabel("Remove Zip Tie");
                ZipTies.RemoveAll([this](const SGraphZipTie& Tie) { return Tie.ID == ContextMenuTieID; });
                NotifyCosmeticChange();
            }
            ImGui::EndPopup();
        }

        DrawChoicePopup();
    }

    void CEdNodeGraph::DrawGraphContextMenu()
    {
        if (ActionMenu.Draw(this))
        {
            ImGui::CloseCurrentPopup();
        }
    }

    void CEdNodeGraph::DrawNodeContextMenu(CEdGraphNode* Node)
    {
        if (Node != nullptr)
        {
            ImGui::TextDisabled("%s", *FString(Node->GetNodeDisplayName()));
            ImGui::Separator();

            Node->DrawContextMenu();

            DrawNodeMenuItems(Node);

            FString Code;
            if (GetNodeGeneratedCode(Node, Code) && ImGui::MenuItem(LE_ICON_CODE_BRACES " Show Generated Code"))
            {
                CodeViewNodeID = Node->GetNodeID();
                bOpenCodeView  = true;
            }

            if (Node->IsCommentNode() && ImGui::MenuItem(LE_ICON_RENAME " Rename", "F2"))
            {
                BeginRenameNode(Node);
            }
        }

        if (ImGui::MenuItem(LE_ICON_COMMENT_TEXT_OUTLINE " Comment Selection", "C"))
        {
            WrapSelectionInComment();
        }

        if (ImGui::BeginMenu("Alignment"))
        {
            DrawAlignmentMenuItems();
            ImGui::EndMenu();
        }

        DrawGraphToolsMenuItems();
    }

    void CEdNodeGraph::DrawGraphToolsMenuItems()
    {
        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_AUTO_FIX " Tidy Graph"))
        {
            TidyGraph();
        }
        ImGuiX::TextTooltip("Lay the graph out in columns by distance from the output, ordered to reduce "
                            "crossing wires. Nodes that reach no output get the same layout in a block underneath.");

        TVector<CEdGraphNode*> Dead;
        CollectDeadNodes(Dead);

        // A menu whose entries come and go is harder to learn than one that says there is nothing to do.
        ImGui::BeginDisabled(Dead.IsEmpty());
        if (ImGui::MenuItem(Dead.IsEmpty()
                ? LE_ICON_SELECTION_OFF " No Unused Nodes"
                : *FormatAs<FFixedString>(LE_ICON_SELECTION " Select {} Unused Node{}",
                    Dead.Num(), Dead.Num() == 1 ? "" : "s")))
        {
            SelectDeadNodes();
        }

        if (ImGui::MenuItem(LE_ICON_BROOM " Delete Unused Nodes"))
        {
            DeleteDeadNodes();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Nodes whose result never reaches the output. The compiler already ignores "
                            "them; this removes them from the canvas.");
    }

    void CEdNodeGraph::DrawPinContextMenu(FEdNodeGraphPin* Pin)
    {
    }

    void CEdNodeGraph::HandleRenameShortcut()
    {
        // A second selected node makes the target ambiguous, so rename nothing.
        const bool bCanTakeKey = !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (bCanTakeKey && ImGui::IsKeyPressed(ImGuiKey_F2, false) && Editor.GetSelectedNodeCount() == 1)
        {
            BeginRenameNode(FindNode(Editor.GetSelectedNodes()[0]));
        }

        if (bOpenRenamePopup)
        {
            bOpenRenamePopup = false;
            ImGui::OpenPopup("Rename Node");
        }

        if (!ImGui::BeginPopup("Rename Node"))
        {
            return;
        }

        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }

        ImGui::SetNextItemWidth(200.0f);
        const bool bCommitted = ImGuiX::InputText("##RenameNode", RenameText,
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

        if (bCommitted)
        {
            if (CEdGraphNode* Node = FindNode(RenameNodeID))
            {
                Node->SetRenameText(RenameText);
                Node->NotifyValueEdited();
                GetPackage()->MarkDirty();
            }
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    void CEdNodeGraph::OpenChoicePopup(CEdGraphNode* Node, TVector<FString> InChoices, int32 Current, TFunction<void(int32)> OnChosen)
    {
        if (Node == nullptr || InChoices.IsEmpty())
        {
            return;
        }

        // The item rect is in canvas space here, and the popup opens in screen space after the canvas.
        const ImVec2 Min = Editor.CanvasToScreen(ImGui::GetItemRectMin());
        const ImVec2 Max = Editor.CanvasToScreen(ImGui::GetItemRectMax());

        ChoiceNodeID     = Node->GetNodeID();
        ChoiceCurrent    = Current;
        ChoiceAnchor     = ImVec2(Min.x, Max.y);
        ChoiceWidth      = Max.x - Min.x;
        Choices          = Move(InChoices);
        OnChoiceChosen   = Move(OnChosen);
        bOpenChoicePopup = true;
    }

    void CEdNodeGraph::DrawChoicePopup()
    {
        if (bOpenChoicePopup)
        {
            bOpenChoicePopup = false;
            ImGui::OpenPopup("##NodeChoice");
        }

        if (!ImGui::IsPopupOpen("##NodeChoice"))
        {
            return;
        }

        ImGui::SetNextWindowPos(ChoiceAnchor, ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints(ImVec2(ChoiceWidth, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        if (!ImGui::BeginPopup("##NodeChoice"))
        {
            return;
        }

        for (int32 Index = 0; Index < Choices.Num(); ++Index)
        {
            if (ImGui::Selectable(*Choices[Index], Index == ChoiceCurrent))
            {
                if (FindNode(ChoiceNodeID) != nullptr && OnChoiceChosen)
                {
                    OnChoiceChosen(Index);
                }
            }
            if (Index == ChoiceCurrent && ImGui::IsWindowAppearing())
            {
                ImGui::SetItemDefaultFocus();
            }
        }

        ImGui::EndPopup();
    }

    void CEdNodeGraph::BeginRenameNode(CEdGraphNode* Node)
    {
        if (Node == nullptr || !Node->GetRenameText(RenameText))
        {
            return;
        }

        RenameNodeID = Node->GetNodeID();
        bOpenRenamePopup = true;
    }
}
