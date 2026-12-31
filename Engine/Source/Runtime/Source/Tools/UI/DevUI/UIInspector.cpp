#include "RuntimePCH.h"
#include "UIInspector.h"

#if USING(WITH_DEV_UI)

#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Core/UIBindings.h"
#include "UI/UIScreen.h"
#include "World/World.h"

#include <imgui.h>
#include <imgui_internal.h>

namespace Lumina
{
    static TConsoleVar CVarInspect("UI.Inspect", false, "Shows the elements, rules, data models and events of the pages on screen. In a game build it takes the mouse while the console is open.");

    namespace
    {
        constexpr ImVec4 kInspectorDim(0.55f, 0.55f, 0.58f, 1.0f);
        constexpr ImVec4 kInspectorName(0.60f, 0.80f, 1.00f, 1.0f);
        constexpr ImVec4 kInspectorSource(0.84f, 0.59f, 0.24f, 1.0f);
        constexpr ImU32  kMarginTint = IM_COL32(246, 178, 107, 70);
        constexpr ImU32  kBorderTint = IM_COL32(255, 229, 153, 80);
        constexpr ImU32  kPaddingTint = IM_COL32(147, 196, 125, 80);
        constexpr ImU32  kContentTint = IM_COL32(111, 168, 220, 90);
        constexpr ImU32  kOutlineColor = IM_COL32(120, 190, 255, 255);
        constexpr int32  kMostRowsShown = 200;
        constexpr int32  kMostTextShown = 80;

        NODISCARD FString DescribeDecl(const FUIPropertyDecl& Decl)
        {
            const bool bAsWritten = Decl.Value.Data && !Decl.Value.Data->Written.IsEmpty();
            return Format("{}: {}{}", Decl.IsVariable() ? FStringView(*Decl.Value.Text) : UIStyle::PropertyName(Decl.Prop),
                bAsWritten ? Decl.Value.Data->Written : UIStyle::ToText(Decl.Prop, Decl.Value), Decl.bImportant ? " !important" : "");
        }

        void DrawPair(FStringView Name, FStringView Value)
        {
            ImGui::TextColored(kInspectorName, "%.*s", Name.Len(), Name.GetData());
            ImGui::SameLine();
            ImGui::TextWrapped("%.*s", Value.Len(), Value.GetData());
        }
    }

    void FUIInspector::Draw(const FVector2& Min, const FVector2& Size, const CWorld* World)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = World ? Pages.FindScreen(World) : nullptr;
        if (Screen)
        {
            Screen->Context.KeepEvents(CVarInspect.GetValue());
        }
        if (!CVarInspect.GetValue())
        {
            return;
        }

        Pointed = 0;
        bool bOpen = true;
        ImGui::SetNextWindowSize(ImVec2(760.0f, 620.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(LE_ICON_MAGNIFY " UI Inspector###UIInspector", &bOpen))
        {
            if (!Screen)
            {
                ImGui::TextDisabled("This world shows no pages.");
            }
            else if (ImGui::BeginTabBar("##Views"))
            {
                if (ImGui::BeginTabItem("Elements"))
                {
                    DrawElements(Screen->Context);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Models"))
                {
                    DrawModels(Screen->Context);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Events"))
                {
                    DrawEvents(Screen->Context);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        const bool bOverWindow = ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        const ImVec2 WindowMin = ImGui::GetWindowPos();
        const ImVec2 WindowMax = ImGui::GetWindowPos() + ImGui::GetWindowSize();
        ImGui::End();

        if (Screen && Size.x > 0.0f && Size.y > 0.0f)
        {
            FUIContext& Context = Screen->Context;
            const ImVec2 Mouse = ImGui::GetMousePos();
            if (bPicking && !bOverWindow)
            {
                const FUIElement* Under = Context.ElementAt((FVector2(Mouse.x, Mouse.y) - Min) * Context.Size / Size);
                Pointed = Under ? Under->Handle : 0;
                if (Under && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    Chosen = Under->Handle;
                    bReveal = true;
                    bPicking = false;
                }
            }
            if (const FUIElement* Shown = Context.Resolve(Pointed != 0 ? Pointed : Chosen))
            {
                Outline(*Shown, Context, Min, Size, FVector4(WindowMin.x, WindowMin.y, WindowMax.x, WindowMax.y));
            }
        }
        if (!bOpen)
        {
            FConsoleRegistry::Get().SetAs("UI.Inspect", false);
        }
    }

    void FUIInspector::DrawElements(FUIContext& Context)
    {
        if (ImGui::Checkbox("Pick from the picture", &bPicking) && bPicking)
        {
            Chosen = 0;
        }
        if (const FUIElement* Focused = Context.GetFocused())
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("Focused"))
            {
                Chosen = Focused->Handle;
                bReveal = true;
            }
        }
        if (ImGui::BeginChild("##Tree", ImVec2(ImGui::GetContentRegionAvail().x * 0.45f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX, ImGuiWindowFlags_HorizontalScrollbar))
        {
            for (const TUniquePtr<FUIDocument>& Page : Context.GetDocuments())
            {
                ImGui::PushID(Page.Get());
                ImGui::TextColored(kInspectorSource, "%s", *Page->Path);
                DrawTree(*Page->Root);
                ImGui::PopID();
            }
            bReveal = false;
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##Details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders))
        {
            const FUIElement* Element = Context.Resolve(Chosen);
            if (!Element)
            {
                ImGui::TextDisabled("Choose an element.");
            }
            else if (ImGui::BeginTabBar("##Sides"))
            {
                if (ImGui::BeginTabItem("Rules"))
                {
                    DrawRules(*Element);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Box"))
                {
                    DrawBox(*Element);
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Values"))
                {
                    DrawValues(*Element);
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        ImGui::EndChild();
    }

    void FUIInspector::DrawTree(FUIElement& Element)
    {
        if (Element.bText)
        {
            const FStringView Text = Element.Text.View().TrimStartAndEnd();
            if (!Text.IsEmpty())
            {
                const FStringView Start = Text.Left(kMostTextShown);
                ImGui::TextColored(kInspectorDim, "\"%.*s%s\"", Start.Len(), Start.GetData(), Start.Len() < Text.Len() ? "..." : "");
            }
            return;
        }
        ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth;
        Flags |= Element.FirstChild ? 0 : ImGuiTreeNodeFlags_Leaf;
        Flags |= Element.Handle == Chosen ? ImGuiTreeNodeFlags_Selected : 0;
        if (bReveal && Chosen != 0)
        {
            const FUIElement* Wanted = Element.Context.Resolve(Chosen);
            if (Wanted && Wanted != &Element && Wanted->IsInside(&Element))
            {
                ImGui::SetNextItemOpen(true);
            }
        }
        const bool bDim = Element.bInternal || Element.Style.Box.Display == EUIDisplay::None;
        if (bDim)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kInspectorDim);
        }
        const bool bOpen = ImGui::TreeNodeEx(reinterpret_cast<void*>(Element.Handle), Flags, "%s", *Element.Describe());
        if (bDim)
        {
            ImGui::PopStyleColor();
        }
        if (bReveal && Element.Handle == Chosen)
        {
            ImGui::SetScrollHereY();
        }
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
        {
            Chosen = Element.Handle;
        }
        if (ImGui::IsItemHovered())
        {
            Pointed = Element.Handle;
        }
        if (bOpen)
        {
            for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
            {
                DrawTree(*Child);
            }
            ImGui::TreePop();
        }
    }

    void FUIInspector::DrawRules(const FUIElement& Element)
    {
        for (const FUIAttribute& Attribute : Element.Attributes)
        {
            FString Name(*Attribute.Name);
            Name.ToLower();
            DrawPair(Name, Attribute.Value);
        }
        const TSharedPtr<const FUIStyleSet> Styles = Element.Document ? Element.Document->Styles : nullptr;

        // From strongest to weakest, where the element's own come first.
        TVector<const TVector<FUIPropertyDecl>*> Groups;
        TVector<const FUIStyleSet::FActiveRule*> Rules;
        Groups.Add(&Element.Inline);
        Rules.Add(nullptr);
        if (Styles && Element.Definition)
        {
            for (int32 Index = Element.Definition->Rules.Num() - 1; Index >= 0; --Index)
            {
                const FUIStyleSet::FActiveRule& Rule = Styles->GetRule(Element.Definition->Rules[Index]);
                Groups.Add(Rule.Decls);
                Rules.Add(&Rule);
            }
        }
        const auto IsBeaten = [&](int32 Group, int32 At)
        {
            const FUIPropertyDecl& Decl = (*Groups[Group])[At];
            for (int32 Other = 0; Other < Groups.Num(); ++Other)
            {
                for (int32 Index = 0; Index < Groups[Other]->Num(); ++Index)
                {
                    const FUIPropertyDecl& Against = (*Groups[Other])[Index];
                    const bool bAhead = Other < Group || (Other == Group && Index > At);
                    if (Against.SetsSame(Decl) && (Against.bImportant != Decl.bImportant ? Against.bImportant : bAhead))
                    {
                        return true;
                    }
                }
            }
            return false;
        };
        for (int32 Group = 0; Group < Groups.Num(); ++Group)
        {
            if (Groups[Group]->IsEmpty())
            {
                continue;
            }
            ImGui::Separator();
            if (const FUIStyleSet::FActiveRule* Rule = Rules[Group])
            {
                ImGui::TextUnformatted(*Rule->Rule->Written);
                ImGui::SameLine();
                ImGui::TextColored(kInspectorSource, "%s:%d", *Rule->Sheet->Path, Rule->Rule->Line);
            }
            else
            {
                ImGui::TextUnformatted("Set on the element");
            }
            ImGui::Indent();
            for (int32 Index = 0; Index < Groups[Group]->Num(); ++Index)
            {
                const FString Line = DescribeDecl((*Groups[Group])[Index]);
                if (!IsBeaten(Group, Index))
                {
                    ImGui::TextWrapped("%s", *Line);
                    continue;
                }
                const ImVec2 From = ImGui::GetCursorScreenPos();
                const ImVec2 Extent = ImGui::CalcTextSize(*Line);
                ImGui::TextColored(kInspectorDim, "%s", *Line);
                ImGui::GetWindowDrawList()->AddLine(ImVec2(From.x, From.y + Extent.y * 0.5f), ImVec2(From.x + Extent.x, From.y + Extent.y * 0.5f), ImGui::GetColorU32(kInspectorDim));
            }
            ImGui::Unindent();
        }
    }

    void FUIInspector::DrawBox(const FUIElement& Element)
    {
        const FUIBox& Box = Element.Box;
        const FVector2 Outer = Box.BorderSize();
        const FVector2 Whole = Element.ScrollSize();
        const auto Sides = [](const float (&Of)[4]) { return Format("{} {} {} {}", Of[UITop], Of[UIRight], Of[UIBottom], Of[UILeft]); };
        DrawPair("place", Format("{} {}", Element.Absolute.x, Element.Absolute.y));
        DrawPair("size", Format("{} x {}", Outer.x, Outer.y));
        DrawPair("content", Format("{} x {}", Box.Content.x, Box.Content.y));
        DrawPair("margin", Sides(Box.Margin));
        DrawPair("border", Sides(Box.Border));
        DrawPair("padding", Sides(Box.Padding));
        DrawPair("scrolls", Format("{} {} of {} x {}", Element.ScrollOffset.x, Element.ScrollOffset.y, Whole.x, Whole.y));
        DrawPair("placed in", Element.OffsetParent ? Element.OffsetParent->Describe() : FString("the page"));
        DrawPair("clipped by area", Format("{}", Element.Clip));
        DrawPair("transformed", Element.Transform ? "yes" : "no");
    }

    void FUIInspector::DrawValues(const FUIElement& Element)
    {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##Filter", "Filter", Filter, sizeof(Filter));
        const FStringView Wanted(Filter);
        if (Element.Variables)
        {
            for (const TPair<FName, FString>& Variable : Element.Variables->Values)
            {
                if (Wanted.IsEmpty() || FStringView(*Variable.Key).Contains(Wanted))
                {
                    DrawPair(*Variable.Key, Variable.Value);
                }
            }
        }
        for (uint32 Prop = 0; Prop < kUIPropCount; ++Prop)
        {
            const FStringView Name = UIStyle::PropertyName(EUIProp(Prop));
            if (Wanted.IsEmpty() || Name.Contains(Wanted))
            {
                DrawPair(Name, UIStyle::ToText(EUIProp(Prop), UIStyle::Read(Element.Style, EUIProp(Prop))));
            }
        }
    }

    void FUIInspector::DrawModels(FUIContext& Context)
    {
        for (const TSharedPtr<FUIModel>& Model : Context.Models->GetModels())
        {
            if (!ImGui::TreeNodeEx(Model.Get(), ImGuiTreeNodeFlags_DefaultOpen, "%s", *Model->GetName()))
            {
                continue;
            }
            for (int32 Variable = 0; Variable < Model->NumVariables(); ++Variable)
            {
                TVector<FUIPathStep> Path;
                DrawModelValue(*Model, Variable, Path, *Model->GetVariableName(Variable));
            }
            for (const FName Command : Model->GetCommands())
            {
                ImGui::TextColored(kInspectorDim, "%s()", *Command);
            }
            ImGui::TreePop();
        }
    }

    void FUIInspector::DrawModelValue(const FUIModel& Model, int32 Variable, TVector<FUIPathStep>& Path, FStringView Name)
    {
        const int32 Rows = Model.Num(Variable, Path);
        TVector<FName> Members;
        Model.ListMembers(Variable, Path, Members);
        FUIData Value;
        Model.Read(Variable, Path, Value);
        if (Rows == 0 && Members.IsEmpty())
        {
            DrawPair(Name, Value.AsText());
            return;
        }
        ImGui::PushID(Path.Num());
        const FString Label = Members.IsEmpty() ? Format("{} [{}]", Name, Rows) : FString(Name);
        if (ImGui::TreeNode(*Label))
        {
            for (int32 Row = 0; Row < Math::Min(Rows, kMostRowsShown); ++Row)
            {
                Path.Add(FUIPathStep{ .Index = Row });
                DrawModelValue(Model, Variable, Path, Format("{}", Row));
                Path.RemoveAt(Path.Num() - 1);
            }
            if (Rows > kMostRowsShown)
            {
                ImGui::TextDisabled("%d more", Rows - kMostRowsShown);
            }
            for (const FName Member : Members)
            {
                Path.Add(FUIPathStep{ .Member = Member });
                DrawModelValue(Model, Variable, Path, *Member);
                Path.RemoveAt(Path.Num() - 1);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    void FUIInspector::DrawEvents(FUIContext& Context)
    {
        if (ImGui::SmallButton("Clear"))
        {
            Context.KeepEvents(false);
            Context.KeepEvents(true);
        }
        if (ImGui::BeginChild("##Seen"))
        {
            const bool bAtEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
            for (const FUIContext::FSeenEvent& Seen : Context.GetSeenEvents())
            {
                ImGui::PushID(&Seen);
                ImGui::TextColored(kInspectorDim, "%8.2f", Seen.Time);
                ImGui::SameLine();
                if (ImGui::Selectable(*Format("{}{}  {}", Seen.What, Seen.Times > 1 ? Format(" x{}", Seen.Times) : FString(), Seen.Where), Seen.Target == Chosen))
                {
                    Chosen = Seen.Target;
                    bReveal = true;
                }
                if (ImGui::IsItemHovered())
                {
                    Pointed = Seen.Target;
                }
                ImGui::PopID();
            }
            if (bAtEnd)
            {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }

    void FUIInspector::Outline(const FUIElement& Element, const FUIContext& Context, const FVector2& Min, const FVector2& Size, const FVector4& Covered) const
    {
        const FUIBox& Box = Element.Box;
        const FVector2 Scale = Size / Context.Size;
        ImDrawList* List = ImGui::GetForegroundDrawList(ImGui::GetWindowViewport());
        const auto Corner = [&](FVector2 Point)
        {
            const FVector2 At = Min + Element.ToPage(Point) * Scale;
            return ImVec2(At.x, At.y);
        };
        const auto Fill = [&](FVector2 From, FVector2 Extent, ImU32 Tint, ImU32 Edge)
        {
            const ImVec2 Corners[4] = { Corner(From), Corner(From + FVector2(Extent.x, 0.0f)), Corner(From + Extent), Corner(From + FVector2(0.0f, Extent.y)) };
            List->AddQuadFilled(Corners[0], Corners[1], Corners[2], Corners[3], Tint);
            if (Edge != 0)
            {
                List->AddQuad(Corners[0], Corners[1], Corners[2], Corners[3], Edge);
            }
        };
        const FVector2 Border = Element.Absolute;
        const FString Label = Format("{}  {:.1f} x {:.1f}", Element.Describe(), Box.BorderSize().x, Box.BorderSize().y);
        const ImVec2 Extent = ImGui::CalcTextSize(*Label);
        const ImVec2 Under = Corner(Border + FVector2(0.0f, Box.BorderSize().y));
        const ImVec2 At(Math::Clamp(Under.x, Min.x, Math::Max(Min.x, Min.x + Size.x - Extent.x)), Math::Clamp(Under.y + 2.0f, Min.y, Math::Max(Min.y, Min.y + Size.y - Extent.y)));

        // Everything around the inspector's own window, which has to stay readable.
        const FVector2 Max = Min + Size;
        const FVector4 Strips[] =
        {
            { Min.x, Min.y, Max.x, Covered.y },
            { Min.x, Covered.w, Max.x, Max.y },
            { Min.x, Covered.y, Covered.x, Covered.w },
            { Covered.z, Covered.y, Max.x, Covered.w },
        };
        for (const FVector4& Strip : Strips)
        {
            const ImVec2 From(Math::Max(Strip.x, Min.x), Math::Max(Strip.y, Min.y));
            const ImVec2 To(Math::Min(Strip.z, Max.x), Math::Min(Strip.w, Max.y));
            if (To.x <= From.x || To.y <= From.y)
            {
                continue;
            }
            List->PushClipRect(From, To);
            Fill(Border - FVector2(Box.Margin[UILeft], Box.Margin[UITop]), Box.MarginSize(), kMarginTint, 0);
            Fill(Border, Box.BorderSize(), kBorderTint, kOutlineColor);
            Fill(Border + Box.PaddingOffset(), Box.PaddingSize(), kPaddingTint, 0);
            Fill(Border + Box.ContentOffset(), Box.Content, kContentTint, 0);
            List->AddRectFilled(ImVec2(At.x - 3.0f, At.y - 1.0f), ImVec2(At.x + Extent.x + 3.0f, At.y + Extent.y + 1.0f), IM_COL32(20, 22, 26, 230));
            List->AddText(At, IM_COL32_WHITE, *Label);
            List->PopClipRect();
        }
    }
}

#endif
