#include "RuntimePCH.h"
#include "UIInspector.h"

#if USING(WITH_DEV_UI)

#include "Platform/Time/PlatformTime.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/UIPreview.h"
#include "UI/UIScreen.h"
#include "UIInspectorParts.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/World.h"

#include <imgui.h>

namespace Lumina
{
    namespace
    {
        constexpr ImU32  kMarginTint = IM_COL32(246, 178, 107, 70);
        constexpr ImU32  kBorderTint = IM_COL32(255, 229, 153, 80);
        constexpr ImU32  kPaddingTint = IM_COL32(147, 196, 125, 80);
        constexpr ImU32  kContentTint = IM_COL32(111, 168, 220, 60);
        constexpr ImU32  kOutlineColor = IM_COL32(120, 190, 255, 255);
        constexpr ImU32  kItemColor = IM_COL32(214, 120, 255, 200);
        // Pixels a hand may drift between two clicks.
        constexpr float  kSamePlace = 3.0f;
        constexpr ImU32  kEveryColor = IM_COL32(120, 190, 255, 60);
        constexpr double kMarkSeconds = 0.6;

        // The corners of a rectangle on a page, in the order they are drawn in. False when any of them is behind the view.
        bool FindCorners(const FUIElement& Element, const FUIPageView& View, FVector2 From, FVector2 Extent, ImVec2 (&Out)[4])
        {
            const FVector2 Points[4] = { From, From + FVector2(Extent.x, 0.0f), From + Extent, From + FVector2(0.0f, Extent.y) };
            for (int32 Index = 0; Index < 4; ++Index)
            {
                const TOptional<FVector2> At = View.ToScreen(Element.Context, Element.ToPage(Points[Index]));
                if (!At)
                {
                    return false;
                }
                Out[Index] = ImVec2(At->x, At->y);
            }
            return true;
        }

        void DrawArea(ImDrawList& List, const FUIElement& Element, const FUIPageView& View, FVector2 From, FVector2 Extent, ImU32 Tint, ImU32 Edge)
        {
            ImVec2 Corners[4];
            if (!FindCorners(Element, View, From, Extent, Corners))
            {
                return;
            }
            if (Tint != 0)
            {
                List.AddQuadFilled(Corners[0], Corners[1], Corners[2], Corners[3], Tint);
            }
            if (Edge != 0)
            {
                List.AddQuad(Corners[0], Corners[1], Corners[2], Corners[3], Edge);
            }
        }

        struct FMarkedArea
        {
            FVector2 From;
            FVector2 Extent;
        };

        // The part of Outer that is around Inner.
        void DrawBand(ImDrawList& List, const FUIElement& Element, const FUIPageView& View, const FMarkedArea& Outer, const FMarkedArea& Inner, ImU32 Tint)
        {
            const FVector2 OuterEnd = Outer.From + Outer.Extent;
            const FVector2 InnerEnd = Inner.From + Inner.Extent;
            const auto Part = [&](FVector2 From, FVector2 To)
            {
                if (To.x > From.x && To.y > From.y)
                {
                    DrawArea(List, Element, View, From, To - From, Tint, 0);
                }
            };
            Part(Outer.From, FVector2(OuterEnd.x, Inner.From.y));
            Part(FVector2(Outer.From.x, InnerEnd.y), OuterEnd);
            Part(FVector2(Outer.From.x, Inner.From.y), FVector2(Inner.From.x, InnerEnd.y));
            Part(FVector2(InnerEnd.x, Inner.From.y), FVector2(OuterEnd.x, InnerEnd.y));
        }

        bool LaysOutItems(const FUIElement& Element)
        {
            const EUIDisplay Display = Element.Style.Box.Display;
            return Display == EUIDisplay::Flex || Display == EUIDisplay::InlineFlex || Display == EUIDisplay::Grid || Display == EUIDisplay::InlineGrid;
        }
    }

    TOptional<FVector2> FUIPageView::ToScreen(const FUIContext& Page, FVector2 Point) const
    {
        if (!Plane)
        {
            return Min + Point * Size / Page.Size;
        }
        CCameraSubsystem* Camera = World->GetCamera();
        const FVector2 Viewport = Camera->GetViewportSize();
        const SScreenProjection Seen = Camera->WorldToScreen(Plane->At(Point / Page.Size));
        return Seen.Depth > 0.0f && Viewport.x > 0.0f && Viewport.y > 0.0f ? Min + Seen.Position * Size / Viewport : TOptional<FVector2>();
    }

    TOptional<FVector2> FUIPageView::ToPage(const FUIContext& Page, FVector2 Point) const
    {
        const FVector2 Share = (Point - Min) / Size;
        if (!Plane)
        {
            return Share * Page.Size;
        }
        CCameraSubsystem* Camera = World->GetCamera();
        const SWorldRay Ray = Camera->ScreenToWorldRay(Share * Camera->GetViewportSize());
        const TOptional<FWidgetPlane::FHit> Hit = Ray.bValid ? Plane->Meet({ Ray.Origin, Ray.Direction }) : TOptional<FWidgetPlane::FHit>();
        return Hit ? Hit->Share * Page.Size : TOptional<FVector2>();
    }

    bool FUIInspectorFocus::Keeps(const FUIElement& Element) const
    {
        return Keep && Element.Written.From >= 0 && Element.Written.Path == KeptFile;
    }

    void FUIInspectorFocus::Changed(const FUIElement& Element, FUIInspectorEdit::EKind Kind, FStringView Name, TOptional<FStringView> Value) const
    {
        if (Keeps(Element))
        {
            Keep(Element, { Kind, FString(Name), Value ? TOptional<FString>(FString(*Value)) : TOptional<FString>() });
        }
    }

    void FUIInspector::GatherSurfaces(const FUIPageLock& Pages, CWorld& World)
    {
        const FString Where = Format("{}{}", World.GetName(), !World.IsGameWorld() ? " (editor)" : World.GetNetMode() == ENetMode::Client ? " (guest)" : World.GetNetMode() == ENetMode::Standalone ? "" : " (host)");
        if (const FUIScreen* Front = Pages.FindScreen(&World); Front && !Front->Context.GetDocuments().IsEmpty())
        {
            Surfaces.Add({ Format("{}, on the screen", Where), &World, ECS::NullEntity, Front->Id });
        }
        World.View<const SWidgetComponent>().ForEach([&](ECS::FEntity Entity, const SWidgetComponent& Shown)
        {
            if (Shown.Runtime.Screen != 0)
            {
                Surfaces.Add({ Format("{}, on {}", Where, World.GetEntityName(Entity)), &World, Entity, Shown.Runtime.Screen });
            }
        });
    }

    void FUIInspector::Begin(TSpan<CWorld* const> Worlds)
    {
        const FUIPageLock Pages;
        Surfaces.Reset();
        for (CWorld* World : Worlds)
        {
            GatherSurfaces(Pages, *World);
        }
        Watch(Pages);
    }

    void FUIInspector::Begin(const FUIPreview& Preview)
    {
        const FUIPageLock Pages;
        Surfaces.Reset();
        if (Preview.IsValid())
        {
            Surfaces.Add({ .Name = "Preview", .Screen = Preview.GetScreen() });
        }
        Watch(Pages);
    }

    void FUIInspector::Watch(const FUIPageLock& Pages)
    {
        Marked = std::exchange(Focus.Pointed, 0);
        const int32 Now = Surfaces.IndexOfByPredicate([&](const FSurface& Surface) { return Surface.Screen == Watched.Screen; });
        bChosen = bChosen && Now >= 0;
        const FSurface Wanted = Surfaces.IsEmpty() ? FSurface() : Surfaces[bChosen ? Now : 0];
        if (Wanted.Screen != Watched.Screen)
        {
            Leave(Pages);
        }
        Watched = Wanted;
        if (FUIScreen* Screen = Pages.FindScreen(Watched.Screen))
        {
            Screen->Context.Watch(true);
            Details.HoldStates(Screen->Context);
            for (const TUniquePtr<FUIDocument>& Page : Screen->Context.GetDocuments())
            {
                // What rows are made from comes before them and is never shown.
                const FUIElement* Found = nullptr;
                if (!Sought.IsEmpty())
                {
                    Page->Root->QueryEach(Sought, [&](const FUIElement& Each)
                    {
                        Found = Found && !Each.IsShown() ? Found : &Each;
                        return !Each.IsShown();
                    });
                }
                if (Found)
                {
                    Focus.Choose(Found->Handle);
                    Sought = {};
                }
            }
        }
    }

    void FUIInspector::Leave(const FUIPageLock& Pages)
    {
        if (FUIScreen* Screen = Pages.FindScreen(Watched.Screen))
        {
            Details.ReleaseStates(Screen->Context);
            Screen->Context.Watch(false);
        }
        Watched = FSurface();
        Focus.Chosen = 0;
        bPicking = false;
    }

    void FUIInspector::End()
    {
        const FUIPageLock Pages;
        Leave(Pages);
        Surfaces.Reset();
        bChosen = false;
    }

    const char* FUIInspector::NameOf(EUIInspectorPanel Panel)
    {
        constexpr const char* kNames[] = { "Elements", "Details", "Speed", "Models", "Events", "Problems" };
        static_assert(std::size(kNames) == int32(EUIInspectorPanel::Count));
        return kNames[int32(Panel)];
    }

    void FUIInspector::DrawToolbar()
    {
        if (Surfaces.Num() > 1)
        {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##Surface", *Watched.Name))
            {
                for (const FSurface& Surface : Surfaces)
                {
                    ImGui::PushID(int32(Surface.Screen));
                    if (ImGui::Selectable(*Surface.Name, Surface.Screen == Watched.Screen))
                    {
                        const FUIPageLock Pages;
                        Leave(Pages);
                        Watched = Surface;
                        bChosen = true;
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        }
        ImGui::BeginDisabled(bPicking || Watched.Screen == 0);
        if (ImGui::Button(bPicking ? LE_ICON_TARGET " Click an element" : LE_ICON_TARGET " Pick"))
        {
            bPicking = true;
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Chooses the element under the next click on the picture. Escape stops it.");
        if (bPicking && ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            bPicking = false;
        }
        InspectorUI::Wrap(ImGui::CalcTextSize("Focused").x + ImGui::GetStyle().FramePadding.x * 2.0f);
        ImGui::BeginDisabled(Watched.Screen == 0);
        if (ImGui::Button("Focused"))
        {
            const FUIPageLock Pages;
            const FUIScreen* Screen = Pages.FindScreen(Watched.Screen);
            if (const FUIElement* Focused = Screen ? Screen->Context.GetFocused() : nullptr)
            {
                Focus.Choose(Focused->Handle);
            }
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Chooses whatever has the keyboard.");
        InspectorUI::Wrap(ImGui::CalcTextSize("Flash changes").x + ImGui::GetFrameHeight());
        DrawMarkSwitches();
    }

    void FUIInspector::DrawMarkSwitches()
    {
        ImGui::Checkbox("Flash changes", &bMarkChanges);
        ImGui::SetItemTooltip("Red for painted again, blue for laid out again.");
        InspectorUI::Wrap(ImGui::CalcTextSize("Outline everything").x + ImGui::GetFrameHeight());
        ImGui::Checkbox("Outline everything", &bOutlineAll);
        ImGui::SetItemTooltip("Draws the border of every element that is shown.");
    }

    void FUIInspector::DrawPanel(EUIInspectorPanel Panel)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.FindScreen(Watched.Screen);
        if (!Screen)
        {
            ImGui::TextDisabled("There is no page to look at.");
            return;
        }
        FUIContext& Context = Screen->Context;
        switch (Panel)
        {
        case EUIInspectorPanel::Elements: Tree.Draw(Context, Focus); break;
        case EUIInspectorPanel::Details:  Details.Draw(Context, Focus); break;
        case EUIInspectorPanel::Speed:    Speed.Draw(Screen->Manager, Context, Focus); break;
        case EUIInspectorPanel::Models:   Models.Draw(Context, Focus); break;
        case EUIInspectorPanel::Events:   Events.Draw(Context, Focus); break;
        case EUIInspectorPanel::Problems: DrawProblems(Screen->Manager); break;
        case EUIInspectorPanel::Count:    break;
        }
    }

    bool FUIInspector::DrawWindow(const FVector2& Min, const FVector2& Size, CWorld* World)
    {
        Begin(World ? TSpan<CWorld* const>(&World, 1) : TSpan<CWorld* const>());
        bool bOpen = true;
        ImGui::SetNextWindowSize(ImVec2(860.0f, 680.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(LE_ICON_MAGNIFY " UI Inspector###UIInspector", &bOpen))
        {
            DrawToolbar();
            if (ImGui::BeginTabBar("##Views"))
            {
                for (int32 Index = 0; Index < int32(EUIInspectorPanel::Count); ++Index)
                {
                    const EUIInspectorPanel Panel = EUIInspectorPanel(Index);
                    // Has its place next to the elements.
                    if (Panel == EUIInspectorPanel::Details || !ImGui::BeginTabItem(NameOf(Panel)))
                    {
                        continue;
                    }
                    const bool bElements = Panel == EUIInspectorPanel::Elements;
                    const ImVec2 Room(bElements ? ImGui::GetContentRegionAvail().x * 0.42f : 0.0f, 0.0f);
                    if (ImGui::BeginChild("##Panel", Room, bElements ? ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX : ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar))
                    {
                        DrawPanel(Panel);
                    }
                    ImGui::EndChild();
                    if (bElements)
                    {
                        ImGui::SameLine();
                        if (ImGui::BeginChild("##Details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders))
                        {
                            DrawPanel(EUIInspectorPanel::Details);
                        }
                        ImGui::EndChild();
                    }
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        ImGui::End();
        DrawMarks(*ImGui::GetBackgroundDrawList(), World, Min, Size, !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow));
        if (!bOpen)
        {
            End();
        }
        return bOpen;
    }

    void FUIInspector::DrawProblems(FUIManager& Manager) const
    {
        if (ImGui::SmallButton("Clear"))
        {
            Manager.ForgetProblems();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Of every page since the game started, the ones before the inspector was opened too.");
        const double Now = PlatformTime::Seconds();
        for (int32 Index = Manager.GetProblems().Num() - 1; Index >= 0; --Index)
        {
            const FUIKnownProblem& Problem = Manager.GetProblems()[Index];
            ImGui::PushID(Index);
            ImGui::Separator();
            InspectorUI::ColoredText(Problem.bError ? InspectorUI::Wrong : InspectorUI::Source, Problem.bError ? "error" : "warning");
            ImGui::SameLine();
            InspectorUI::ColoredText(InspectorUI::Dim, Format("{}x, last {:.0f} s ago", Problem.Times, Now - Problem.LastTime));
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy"))
            {
                ImGui::SetClipboardText(*Problem.Message);
            }
            if (Problem.Line > 0)
            {
                ImGui::SameLine();
                InspectorUI::SourceLink(Focus, *Problem.Path, Problem.Line);
            }
            ImGui::TextWrapped("%s", *Problem.Message);
            ImGui::PopID();
        }
    }

    const FUIElement* FUIInspector::FindBehind(FUIContext& Context, const FVector2& At)
    {
        TVector<const FUIElement*> Through;
        for (const uint64 Handle : PickedThrough)
        {
            if (const FUIElement* Element = Context.Resolve(Handle))
            {
                Through.Add(Element);
            }
        }
        const FUIElement* Found = Context.ElementAt(At, Through);
        if (!Found && !Through.IsEmpty())
        {
            PickedThrough.Reset();
            Found = Context.ElementAt(At);
        }
        return Found;
    }

    void FUIInspector::DrawMarks(ImDrawList& List, CWorld* World, const FVector2& Min, const FVector2& Size, bool bHovered)
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = World == Watched.World ? Pages.FindScreen(Watched.Screen) : nullptr;
        if (!Screen || Size.x <= 0.0f || Size.y <= 0.0f)
        {
            return;
        }
        FUIContext& Context = Screen->Context;
        FUIPageView View{ .Min = Min, .Size = Size, .World = World };
        if (const SWidgetComponent* Shown = Watched.Widget != ECS::NullEntity ? World->TryGetComponent<const SWidgetComponent>(Watched.Widget) : nullptr)
        {
            View.Plane = FWidgetPlane::Of(*World, Watched.Widget, *Shown);
        }

        if (bPicking && bHovered)
        {
            const ImVec2 Mouse = ImGui::GetMousePos();
            const TOptional<FVector2> At = View.ToPage(Context, FVector2(Mouse.x, Mouse.y));
            const FVector2 Place(Mouse.x, Mouse.y);
            const bool bSamePlace = Math::Length(Place - PickedAt) <= kSamePlace;
            if (!bSamePlace)
            {
                PickedThrough.Reset();
            }
            const bool bClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            const FUIElement* Under = At ? FindBehind(Context, *At) : nullptr;
            if (Under && bClicked && bSamePlace && Under->Handle == Focus.Chosen && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                PickedThrough.Add(Focus.Chosen);
                Under = FindBehind(Context, *At);
            }
            Marked = Under ? Under->Handle : 0;
            if (Under && bClicked)
            {
                Focus.Choose(Under->Handle);
                PickedAt = Place;
                bPicking = false;
            }
        }

        List.PushClipRect(ImVec2(Min.x, Min.y), ImVec2(Min.x + Size.x, Min.y + Size.y), true);
        for (const TUniquePtr<FUIDocument>& Page : Context.GetDocuments())
        {
            if (!bOutlineAll || !Page->bVisible)
            {
                continue;
            }
            Page->Root->ForEachBelow([&](const FUIElement& Element)
            {
                if (!Element.bText && Element.IsShown())
                {
                    DrawArea(List, Element, View, Element.Absolute, Element.Box.BorderSize(), 0, kEveryColor);
                }
            });
        }
        if (bMarkChanges)
        {
            MarkChanges(List, Context, View);
        }
        // The chosen one stays marked, so only its border is.
        const FUIElement* Chosen = Context.Resolve(Focus.Chosen);
        const FUIElement* Pointed = Context.Resolve(Marked);
        if (Chosen && Chosen != Pointed && Chosen->IsShown())
        {
            Outline(List, *Chosen, View, false);
        }
        if (Pointed)
        {
            Outline(List, *Pointed, View, true);
        }
        List.PopClipRect();
    }

    void FUIInspector::MarkChanges(ImDrawList& List, const FUIContext& Context, const FUIPageView& View) const
    {
        if (!Context.Trace)
        {
            return;
        }
        const double Now = PlatformTime::Seconds();
        for (const auto& [Handle, Cost] : Context.Trace->GetCosts())
        {
            const auto Strength = [&](EUIWork Work) { return int32(255.0 * Math::Clamp(1.0 - (Now - Cost.LastAt[int32(Work)]) / kMarkSeconds, 0.0, 1.0)); };
            const int32 Painted = Strength(EUIWork::Paint);
            const int32 LaidOut = Strength(EUIWork::Layout);
            const FUIElement* Element = Painted > 0 || LaidOut > 0 ? Context.Resolve(Handle) : nullptr;
            const FUIElement* Box = Element && Element->bText ? Element->Parent : Element;
            if (Box && Box->IsShown())
            {
                const ImU32 Color = Painted > 0 ? IM_COL32(255, 80, 60, Painted) : IM_COL32(80, 140, 255, LaidOut);
                DrawArea(List, *Box, View, Box->Absolute, Box->Box.BorderSize(), 0, Color);
            }
        }
    }

    void FUIInspector::Outline(ImDrawList& List, const FUIElement& Element, const FUIPageView& View, bool bTinted) const
    {
        const FUIBox& Box = Element.Box;
        const FVector2 Border = Element.Absolute;
        if (bTinted)
        {
            const FMarkedArea Areas[] = {
                { Border - FVector2(Box.Margin[UILeft], Box.Margin[UITop]), Box.MarginSize() },
                { Border, Box.BorderSize() },
                { Border + Box.PaddingOffset(), Box.PaddingSize() },
                { Border + Box.ContentOffset(), Box.Content },
            };
            DrawBand(List, Element, View, Areas[0], Areas[1], kMarginTint);
            DrawBand(List, Element, View, Areas[1], Areas[2], kBorderTint);
            DrawBand(List, Element, View, Areas[2], Areas[3], kPaddingTint);
            DrawArea(List, Element, View, Areas[3].From, Areas[3].Extent, kContentTint, 0);
        }
        DrawArea(List, Element, View, Border, Box.BorderSize(), 0, kOutlineColor);
        if (LaysOutItems(Element))
        {
            for (const FUIElement* Item = Element.FirstElement(); Item; Item = Item->NextElement())
            {
                DrawArea(List, *Item, View, Item->Absolute, Item->Box.BorderSize(), 0, kItemColor);
            }
        }

        const TOptional<FVector2> Under = View.ToScreen(Element.Context, Element.ToPage(Border + FVector2(0.0f, Box.BorderSize().y)));
        if (!Under)
        {
            return;
        }
        const FString Label = Format("{}  {:.1f} x {:.1f}", Element.Describe(), Box.BorderSize().x, Box.BorderSize().y);
        const ImVec2 Extent = ImGui::CalcTextSize(*Label);
        const ImVec2 At(Math::Clamp(Under->x, View.Min.x, Math::Max(View.Min.x, View.Min.x + View.Size.x - Extent.x)),
            Math::Clamp(Under->y + 2.0f, View.Min.y, Math::Max(View.Min.y, View.Min.y + View.Size.y - Extent.y)));
        List.AddRectFilled(ImVec2(At.x - 3.0f, At.y - 1.0f), ImVec2(At.x + Extent.x + 3.0f, At.y + Extent.y + 1.0f), IM_COL32(20, 22, 26, 230));
        List.AddText(At, IM_COL32_WHITE, *Label);
    }
}

#endif
