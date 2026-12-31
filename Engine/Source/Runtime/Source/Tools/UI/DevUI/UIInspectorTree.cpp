#include "RuntimePCH.h"
#include "UIInspector.h"

#if USING(WITH_DEV_UI)

#include "FileSystem/FileSystem.h"
#include "Platform/Time/PlatformTime.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIResources.h"
#include "UIInspectorParts.h"

#include <imgui.h>

namespace Lumina
{
    namespace
    {
        constexpr int32  kMostLettersShown = 60;
        // Pages change under a search, so it is made again this often.
        constexpr double kSearchSeconds = 0.5;
        constexpr float  kIndent = 14.0f;
        constexpr uint8  kOpenBit = 1u << 0;
        constexpr uint8  kShownBit = 1u << 1;

        struct FMark
        {
            const char* Glyph;
            const char* Meaning;
        };

        constexpr FMark kReadsData{ LE_ICON_DATABASE, "reads a data model" };

        // Leads to this element and no other, as long as ids are not used twice.
        FString SelectorOf(const FUIElement& Element)
        {
            FString Out = Element.Describe();
            for (const FUIElement* At = &Element; At->Id.IsNone() && At->Parent; At = At->Parent)
            {
                Out = Format("{} > {}", At->Parent->Describe(), Out);
            }
            return Out;
        }

        template<typename TVisit>
        void ForEachMark(const FUIElement& Element, TVisit&& Visit)
        {
            constexpr FMark kListens{ LE_ICON_LIGHTNING_BOLT, "has listeners" };
            constexpr FMark kMoves{ LE_ICON_ANIMATION_PLAY, "is moving" };
            constexpr FMark kTransformed{ LE_ICON_AXIS_ARROW, "is transformed" };
            constexpr FMark kOnTop{ LE_ICON_LAYERS, "is on top of the page" };
            const auto Add = [&](bool bIs, const FMark& Mark)
            {
                if (bIs)
                {
                    Visit(Mark);
                }
            };
            Add(Element.bHasBinding, kReadsData);
            Add(Element.bHasListeners, kListens);
            Add(Element.Animation != nullptr, kMoves);
            Add(Element.Transform && Element.OwnTransform, kTransformed);
            Add(Element.bOnTop, kOnTop);
        }

        NODISCARD const char* IconOf(const FUIElement& Element)
        {
            const FUINames& Names = Element.Context.Resources.Names;
            if (Element.bText)
            {
                return LE_ICON_FORMAT_TEXT;
            }
            if (Element.Is(Names.Image) || Element.Is(Names.Drawing))
            {
                return LE_ICON_IMAGE;
            }
            if (Element.Is(Names.Button))
            {
                return LE_ICON_GESTURE_TAP_BUTTON;
            }
            if (Element.Control && !Element.bInternal)
            {
                return LE_ICON_FORM_TEXTBOX;
            }
            return LE_ICON_CHECKBOX_BLANK_OUTLINE;
        }

        NODISCARD bool IsBlank(const FUIElement& Element)
        {
            return Element.bText && Element.Text.View().TrimStartAndEnd().IsEmpty();
        }

        // Shown behind the name of the element rather than on a row below.
        NODISCARD const FUIElement* OnlyText(const FUIElement& Element)
        {
            const FUIElement* First = Element.FirstChild;
            return First && First->bText && !First->Next && !IsBlank(*First) ? First : nullptr;
        }

        NODISCARD FString Quote(const FUIElement& Text)
        {
            const FStringView Whole = Text.Text.View().TrimStartAndEnd();
            const FStringView Start = Whole.Left(kMostLettersShown);
            FString Out = Format("\"{}{}\"", Start, Start.Len() < Whole.Len() ? "..." : "");
            Algo::ReplaceIf(Out.begin(), Out.end(), [](char Letter) { return Letter == '\n' || Letter == '\r' || Letter == '\t'; }, ' ');
            return Out;
        }
    }

    void FUIInspectorTree::Draw(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        ImGui::SetNextItemWidth(-1.0f);
        const bool bTyped = ImGui::InputTextWithHint("##Search", LE_ICON_MAGNIFY " Find by selector or text", Search, sizeof(Search));
        if (Search[0] != 0 && (bTyped || PlatformTime::Seconds() - SearchedAt > kSearchSeconds))
        {
            Find(Context);
        }

        bByPlace = Focus.Keep != nullptr;
        uint64 Now = 0;
        for (const TUniquePtr<FUIDocument>& Page : Context.GetDocuments())
        {
            Now = Now * 31 + Page->Root->Handle;
            Page->Root->ForEachBelow([&](const FUIElement& Element) { Now = Now * 31 + Element.Handle; });
        }
        if (std::exchange(Shape, Now) != Now)
        {
            List.MarkTreeDirty();
        }
        const FTreeListViewContext Shown = MakeRows(Context, Focus);
        List.RebuildIfDirty(Shown);
        Reveal(Context, Focus);
        Focus.bReveal = false;
        List.Draw(Shown);
        if (FUIElement* Element = Context.Resolve(std::exchange(Doomed, 0)))
        {
            Context.Destroy(*Element);
        }
    }

    FTreeListViewContext FUIInspectorTree::MakeRows(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        const auto ElementOf = [&Context](FTreeListView& Tree, FTreeNodeID Row) { return Context.Resolve(Tree.Get<uint64>(Row)); };
        FTreeListViewContext Out;
        Out.IndentPerDepth = kIndent;
        Out.bFilterActive = Search[0] != 0;
        Out.FilterVersion = FoundVersion;
        Out.FilterFunction = [this](FTreeListView& Tree, FTreeNodeID Row) { return Found.Contains(Tree.Get<uint64>(Row)); };
        Out.RebuildTreeFunction = [this, &Context](FTreeListView&) { Rebuild(Context); };
        Out.PrepareRowFunction = [this, &Context](FTreeListView&, FTreeNodeID Row) { PrepareRow(Context, Row); };
        Out.ItemSelectedFunction = [this, &Focus, ElementOf](FTreeListView& Tree, FTreeNodeID Row, bool)
        {
            const FUIElement* Element = Tree.IsValid(Row) ? ElementOf(Tree, Row) : nullptr;
            // Text has nothing of its own to look at.
            const FUIElement* Chosen = Element && Element->bText ? Element->Parent : Element;
            Focus.Chosen = Chosen ? Chosen->Handle : 0;
            Selected = Focus.Chosen;
        };
        Out.HoveredFunction = [&Focus, ElementOf](FTreeListView& Tree, FTreeNodeID Row)
        {
            const FUIElement* Element = ElementOf(Tree, Row);
            if (!Element)
            {
                return;
            }
            Focus.Pointed = Element->Handle;
            FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(Row);
            Display.TooltipTitle = Element->bText ? FString("text") : Element->Describe();
            Display.TooltipSubtitle = Element->Parent ? Format("{:.5g} x {:.5g} at {:.5g}, {:.5g}", Element->Box.BorderSize().x, Element->Box.BorderSize().y, Element->Absolute.x, Element->Absolute.y) : FString(*Element->Document->Path);
            Display.TooltipChips.Reset();
            ForEachMark(*Element, [&](const FMark& Mark) { Display.TooltipChips.Add(Format("{} {}", Mark.Glyph, Mark.Meaning)); });
        };
        Out.ItemContextMenuFunction = [this, &Focus, ElementOf](FTreeListView& Tree, FTreeNodeID Row)
        {
            FUIElement* Element = ElementOf(Tree, Row);
            Element = Element && Element->bText ? Element->Parent : Element;
            if (Element)
            {
                Focus.Pointed = Element->Handle;
                DrawMenu(*Element, Focus);
            }
        };
        Out.Toggles.Add({ LE_ICON_OPEN_IN_NEW, LE_ICON_OPEN_IN_NEW, "Opens the file of the page.", true, [&Focus, ElementOf](FTreeListView& Tree, FTreeNodeID Row)
        {
            if (const FUIElement* Element = ElementOf(Tree, Row))
            {
                InspectorUI::OpenSource(Focus, *Element->Document->Path, 0);
            }
        } });
        Out.Toggles.Add({ LE_ICON_EYE, LE_ICON_EYE_OFF, "Shows or hides it until the page says otherwise.", true, [ElementOf](FTreeListView& Tree, FTreeNodeID Row)
        {
            FUIElement* Element = ElementOf(Tree, Row);
            if (Element && !Element->Parent)
            {
                FUIDocument& Page = *Element->Document;
                Page.bVisible ? Page.Context.Hide(Page) : Page.Context.Show(Page, Page.bModal, false);
            }
            else if (Element)
            {
                Element->Style.Box.Display == EUIDisplay::None ? std::ignore = Element->RemoveProperty("display") : std::ignore = Element->SetProperty("display", "none");
            }
        } });
        return Out;
    }

    void FUIInspectorTree::Rebuild(FUIContext& Context)
    {
        Rows.Reset();
        Selected = 0;
        for (const TUniquePtr<FUIDocument>& Page : Context.GetDocuments())
        {
            const uint64 Key = bByPlace ? GetTypeHash(Page->Path) : Page->Root->Handle;
            const FTreeNodeID Row = AddRow(InvalidTreeNode, *Page->Root, Key);
            if (Known.TryAdd(Key))
            {
                List.Get<FTreeNodeState>(Row).bExpanded = Page->bVisible;
            }
            AddRows(Row, *Page->Root, Key);
        }
    }

    FTreeNodeID FUIInspectorTree::AddRow(FTreeNodeID Above, const FUIElement& Element, uint64 Key)
    {
        const FTreeNodeID Row = List.CreateNode(Above, {}, Key);
        List.EmplaceUserData<uint64>(Row, Element.Handle);
        Rows[Element.Handle] = Row;
        return Row;
    }

    void FUIInspectorTree::AddRows(FTreeNodeID Above, const FUIElement& Element, uint64 AboveKey)
    {
        if (OnlyText(Element))
        {
            return;
        }
        uint64 Place = 0;
        for (const FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
        {
            if (!IsBlank(*Child))
            {
                ++Place;
                const uint64 Key = bByPlace ? Hash::GetHash64(&Place, sizeof(Place), AboveKey) : Child->Handle;
                AddRows(AddRow(Above, *Child, Key), *Child, Key);
            }
        }
    }

    void FUIInspectorTree::PrepareRow(FUIContext& Context, FTreeNodeID Row)
    {
        const FUIElement* Element = Context.Resolve(List.Get<uint64>(Row));
        FTreeNodeState& State = List.Get<FTreeNodeState>(Row);
        FTreeNodeDisplay& Display = List.Get<FTreeNodeDisplay>(Row);
        State.ShownToggles = 0;
        if (!Element)
        {
            return;
        }
        const bool bPage = !Element->Parent;
        const bool bOff = bPage ? !Element->Document->bVisible : !Element->bText && Element->Style.Box.Display == EUIDisplay::None;
        State.ShownToggles = Element->bText ? 0 : bPage ? kOpenBit | kShownBit : kShownBit;
        State.OffToggles = bOff ? kShownBit : 0;
        State.bDimmed = bOff || Element->bInternal || !Element->IsShown();

        Display.IconText = bPage ? LE_ICON_FILE_CODE : IconOf(*Element);
        Display.IconColor = bPage ? InspectorUI::Source : Element->bHasBinding ? InspectorUI::Name : EditorColors::TextMuted();
        Display.IconColor.w = State.bDimmed ? 0.4f : 1.0f;
        Display.DisplayColor = Element->bText ? EditorColors::TextMuted() : EditorColors::TextPrimary();
        // The glyph in the name only makes room for the colored one.
        Display.DisplayName = Format("{} {}", Display.IconText, bPage ? FString(VFS::FileName(*Element->Document->Path)) : Element->bText ? Quote(*Element) : Element->Describe());

        Display.DetailText.Reset();
        ForEachMark(*Element, [&](const FMark& Mark)
        {
            // The color of the row's icon says as much, since most rows of a page read data.
            if (Mark.Glyph != kReadsData.Glyph)
            {
                Display.DetailText.Append(Format("{} ", Mark.Glyph));
            }
        });
        if (const FUIElement* Text = OnlyText(*Element))
        {
            Display.DetailText.Append(Quote(*Text));
        }
        if (bPage && Element->Document->bModal)
        {
            Display.DetailText.Append("modal");
        }
    }

    void FUIInspectorTree::Reveal(const FUIContext& Context, const FUIInspectorFocus& Focus)
    {
        if (!Focus.bReveal && Focus.Chosen == Selected)
        {
            return;
        }
        Selected = Focus.Chosen;
        const FTreeNodeID* Row = nullptr;
        for (const FUIElement* Element = Context.Resolve(Focus.Chosen); Element && !Row; Element = Element->Parent)
        {
            Row = Rows.Find(Element->Handle);
        }
        if (Row)
        {
            List.SetSelectionSilent(*Row);
        }
        if (Row && Focus.bReveal)
        {
            List.RequestScrollToNode(*Row);
        }
    }

    void FUIInspectorTree::Find(FUIContext& Context)
    {
        SearchedAt = PlatformTime::Seconds();
        THashSet<uint64> Before = Move(Found);
        Found.Reset();
        TVector<FUISelector> Selectors;
        const bool bSelects = FUIStyleSheet::ParseSelectors(Search, Selectors);
        const FStringView Wanted(Search);
        for (const TUniquePtr<FUIDocument>& Page : Context.GetDocuments())
        {
            Page->Root->ForEachBelow([&](const FUIElement& Element)
            {
                const bool bMatches = Element.bText ? ContainsIgnoreCase(Element.Text.View(), Wanted)
                    : (bSelects && Algo::AnyOf(Selectors, [&](const FUISelector& Selector) { return Selector.Matches(Element); })) || ContainsIgnoreCase(Element.Describe().View(), Wanted);
                if (bMatches)
                {
                    Found.Add(Element.bText && OnlyText(*Element.Parent) ? Element.Parent->Handle : Element.Handle);
                }
            });
        }
        // The rows are only filtered again when the answer is a different one.
        const bool bSame = Before.Num() == Found.Num() && Algo::AllOf(Found, [&](uint64 Handle) { return Before.Contains(Handle); });
        FoundVersion += bSame ? 0 : 1;
    }

    void FUIInspectorTree::DrawMenu(FUIElement& Element, const FUIInspectorFocus& Focus)
    {
        if (!Element.Parent)
        {
            if (ImGui::MenuItem(LE_ICON_OPEN_IN_NEW " Open the file"))
            {
                InspectorUI::OpenSource(Focus, *Element.Document->Path, 0);
            }
            if (ImGui::MenuItem("Copy its path"))
            {
                ImGui::SetClipboardText(*Element.Document->Path);
            }
            ImGui::Separator();
        }
        if (Focus.DrawMenu && Focus.Keeps(Element))
        {
            Focus.DrawMenu(Element);
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Copy selector"))
        {
            ImGui::SetClipboardText(*SelectorOf(Element));
        }
        if (ImGui::MenuItem("Copy markup"))
        {
            FString Markup;
            Element.WriteMarkup(Markup);
            ImGui::SetClipboardText(*Markup);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Scroll to it"))
        {
            Element.ScrollIntoView(EUIScrollTo::Center, EUIScrollTo::Nearest);
        }
        if (ImGui::MenuItem("Focus it"))
        {
            Element.Context.Focus(Element, true);
        }
        if (ImGui::MenuItem("Click it"))
        {
            Element.Context.Click(Element);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Take it away for now", nullptr, false, Element.Parent != nullptr))
        {
            Doomed = Element.Handle;
        }
    }
}

#endif
