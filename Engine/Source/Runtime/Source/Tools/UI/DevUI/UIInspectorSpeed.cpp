#include "RuntimePCH.h"
#include "UIInspector.h"

#if USING(WITH_DEV_UI)

#include "Containers/Algorithm.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIRenderer.h"
#include "UI/Core/UIResources.h"
#include "UI/UIManager.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UIInspectorParts.h"

#include <imgui.h>

namespace Lumina
{
    namespace
    {
        struct FStepLook
        {
            const char* Name;
            const char* Meaning;
            ImU32       Color;
        };

        constexpr FStepLook kSteps[] =
        {
            { "Models",    "Reading data models and changing the pages to match.", IM_COL32(110, 160, 235, 255) },
            { "Style",     "Finding the rules of elements and working out their values.", IM_COL32(150, 120, 225, 255) },
            { "Layout",    "Giving every box its size and place.", IM_COL32(230, 150, 70, 255) },
            { "Placement", "Scrolling, transforms, clipping and the order things are drawn in.", IM_COL32(220, 195, 80, 255) },
            { "Gather",    "Walking over everything in sight.", IM_COL32(90, 185, 150, 255) },
            { "Paint",     "Turning elements that look different into quads.", IM_COL32(215, 95, 95, 255) },
            { "Build",     "Putting all quads into one list for the GPU.", IM_COL32(130, 175, 90, 255) },
        };
        static_assert(std::size(kSteps) == int32(EUIStep::Count));
        constexpr ImU32 kOtherColor = IM_COL32(120, 120, 126, 255);
        // Below this the causes stand under the steps rather than next to them.
        constexpr float kLeastWidthForTwo = 900.0f;
        constexpr int32 kMostHabits = 8;
        // An update faster than this does not fill the graph.
        constexpr float kLeastScale = 0.25f;
        constexpr int32 kMostCostsShown = 100;

        NODISCARD FStringView NameOf(EUIChange Kind)
        {
            switch (Kind)
            {
            case EUIChange::Attribute: return "attribute";
            case EUIChange::Class:     return "class";
            case EUIChange::State:     return "state";
            case EUIChange::Property:  return "property";
            case EUIChange::Text:      return "text";
            case EUIChange::Added:     return "added";
            case EUIChange::Removed:   return "taken away";
            case EUIChange::Scrolled:  return "scrolled";
            case EUIChange::Animated:  return "animating";
            case EUIChange::Surface:   return "whole page";
            case EUIChange::Data:      return "data";
            }
            return {};
        }

        NODISCARD float OtherOf(const FUITrace::FUpdate& Update)
        {
            float Known = 0.0f;
            for (const float Step : Update.Steps)
            {
                Known += Step;
            }
            return Math::Max(Update.Whole - Known, 0.0f);
        }

        NODISCARD FString SizeText(uint64 Bytes)
        {
            return Bytes < (1u << 20) ? Format("{:.0f} KB", double(Bytes) / 1024.0) : Format("{:.1f} MB", double(Bytes) / (1024.0 * 1024.0));
        }
    }

    void FUIInspectorSpeed::Draw(FUIManager& Manager, FUIContext& Context, FUIInspectorFocus& Focus)
    {
        if (!Context.Trace)
        {
            return;
        }
        int32 Elements = 0;
        int32 NotShown = 0;
        for (const TUniquePtr<FUIDocument>& Page : Context.GetDocuments())
        {
            Page->Root->ForEachBelow([&](const FUIElement& Element)
            {
                Elements += Element.bText ? 0 : 1;
                NotShown += !Element.bText && (!Page->bVisible || !Element.IsShown()) ? 1 : 0;
            });
        }
        InspectorUI::Text(Format("{} pages with {} elements, {} of them not shown. {} updates since this opened, {} of which changed what is on screen.", Context.GetDocuments().Num(), Elements, NotShown, Context.Trace->GetNumUpdates(),
            Context.Trace->GetNumDrawn()));
        ImGui::SameLine();
        if (ImGui::SmallButton("Start over"))
        {
            Context.Trace->ForgetWork();
            Update = 0;
        }
        ImGui::TextDisabled("A page that does not change costs nothing. Watching makes everything a little slower than it is without the inspector.");
        if (Context.Trace->GetUpdates().IsEmpty())
        {
            ImGui::TextDisabled("Nothing changed yet.");
            return;
        }
        DrawGraph(Context);
        if (ImGui::BeginChild("##Below"))
        {
            DrawUpdate(Context, Focus);
            DrawCosts(Context, Focus);
            DrawMemory(Manager);
        }
        ImGui::EndChild();
    }

    void FUIInspectorSpeed::DrawGraph(FUIContext& Context)
    {
        const TRingBuffer<FUITrace::FUpdate>& Updates = Context.Trace->GetUpdates();
        const uint64 First = Context.Trace->GetNumUpdates() - uint64(Updates.Num()) + 1;
        float Scale = kLeastScale;
        for (int32 Index = 0; Index < Updates.Num(); ++Index)
        {
            Scale = Math::Max(Scale, Updates[Index].Whole);
        }
        const float Width = ImGui::GetContentRegionAvail().x;
        const float Height = ImGui::GetTextLineHeight() * 6.0f;
        const float Bar = Width / float(Math::Max(Updates.Max(), 1));
        const ImVec2 From = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##Graph", ImVec2(Width, Height));
        ImDrawList& List = *ImGui::GetWindowDrawList();
        List.AddRectFilled(From, ImVec2(From.x + Width, From.y + Height), ImGui::GetColorU32(ImGuiCol_FrameBg));
        for (int32 Index = 0; Index < Updates.Num(); ++Index)
        {
            const FUITrace::FUpdate& Shown = Updates[Index];
            const float Left = From.x + Bar * float(Index);
            float Bottom = From.y + Height;
            const auto Stack = [&](float Milliseconds, ImU32 Color)
            {
                const float Top = Bottom - Milliseconds / Scale * Height;
                List.AddRectFilled(ImVec2(Left, Top), ImVec2(Left + Math::Max(Bar - 1.0f, 1.0f), Bottom), Color);
                Bottom = Top;
            };
            for (int32 Step = 0; Step < int32(EUIStep::Count); ++Step)
            {
                Stack(Shown.Steps[Step], kSteps[Step].Color);
            }
            Stack(OtherOf(Shown), kOtherColor);
            if (Update == First + uint64(Index))
            {
                List.AddRect(ImVec2(Left - 1.0f, From.y), ImVec2(Left + Bar, From.y + Height), ImGui::GetColorU32(ImGuiCol_Text));
            }
        }
        const FString Top = Format("{:.2f} ms", Scale);
        List.AddText(ImVec2(From.x + 4.0f, From.y + 2.0f), ImGui::GetColorU32(InspectorUI::Dim), *Top);
        if (ImGui::IsItemHovered())
        {
            const int32 Index = int32((ImGui::GetMousePos().x - From.x) / Bar);
            if (Index >= 0 && Index < Updates.Num())
            {
                ImGui::SetTooltip("%.3f ms, click to look at it", Updates[Index].Whole);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    Update = First + uint64(Index);
                }
            }
        }
        if (Update != 0 && ImGui::SmallButton("Follow the latest"))
        {
            Update = 0;
        }
    }

    void FUIInspectorSpeed::DrawUpdate(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        const TRingBuffer<FUITrace::FUpdate>& Updates = Context.Trace->GetUpdates();
        const uint64 First = Context.Trace->GetNumUpdates() - uint64(Updates.Num()) + 1;
        const int32 At = Update >= First && Update < First + uint64(Updates.Num()) ? int32(Update - First) : Updates.Num() - 1;
        const FUITrace::FUpdate& Shown = Updates[At];
        const auto WorkOf = [&](EUIWork Work) { return Shown.Work[int32(Work)]; };
        ImGui::SeparatorText(At == Updates.Num() - 1 ? "The latest update" : "The chosen update");
        const FString Result = Shown.bDrawn ? Format("{} quads in {} draws, {} layers", Shown.NumQuads, Shown.NumDraws, Shown.NumLayers) : FString("Nothing on screen changed");
        InspectorUI::Text(Format("{:.3f} ms. {} elements styled, {} laid out, {} painted. {}.", Shown.Whole, WorkOf(EUIWork::Style), WorkOf(EUIWork::Layout), WorkOf(EUIWork::Paint), Result));
        const bool bNextToEachOther = ImGui::GetContentRegionAvail().x > kLeastWidthForTwo * ImGuiX::GetUIScale() && ImGui::BeginTable("##Halves", 2, ImGuiTableFlags_SizingStretchSame);
        if (bNextToEachOther)
        {
            ImGui::TableNextColumn();
        }
        if (ImGui::BeginTable("##Steps", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Step");
            ImGui::TableSetupColumn("This one, ms");
            ImGui::TableSetupColumn("Average, ms");
            ImGui::TableSetupColumn("Worst, ms");
            ImGui::TableHeadersRow();
            const auto Row = [&](const char* Name, const char* Meaning, ImU32 Color, auto&& Of)
            {
                float Sum = 0.0f;
                float Worst = 0.0f;
                for (int32 Index = 0; Index < Updates.Num(); ++Index)
                {
                    Sum += Of(Updates[Index]);
                    Worst = Math::Max(Worst, Of(Updates[Index]));
                }
                ImGui::TableNextColumn();
                InspectorUI::ColoredText(ImGui::ColorConvertU32ToFloat4(Color), Name);
                ImGui::SetItemTooltip("%s", Meaning);
                for (const float Value : { Of(Shown), Sum / float(Updates.Num()), Worst })
                {
                    ImGui::TableNextColumn();
                    ImGui::Text("%.3f", Value);
                }
            };
            for (int32 Step = 0; Step < int32(EUIStep::Count); ++Step)
            {
                Row(kSteps[Step].Name, kSteps[Step].Meaning, kSteps[Step].Color, [Step](const FUITrace::FUpdate& Of) { return Of.Steps[Step]; });
            }
            Row("Everything else", "Listeners, controls and animation.", kOtherColor, &OtherOf);
            ImGui::EndTable();
        }
        if (bNextToEachOther)
        {
            ImGui::TableNextColumn();
        }
        DrawCauses(Shown, Focus);
        DrawHabits(Context, Focus);
        if (bNextToEachOther)
        {
            ImGui::EndTable();
        }
    }

    void FUIInspectorSpeed::DrawHabits(FUIContext& Context, FUIInspectorFocus& Focus) const
    {
        struct FHabit
        {
            const FUITrace::FCause* Cause = nullptr;
            int32                   Updates = 0;
        };
        const TRingBuffer<FUITrace::FUpdate>& Updates = Context.Trace->GetUpdates();
        TVector<FHabit> Habits;
        for (int32 Index = 0; Index < Updates.Num(); ++Index)
        {
            for (const FUITrace::FCause& Cause : Updates[Index].Causes)
            {
                FHabit* Known = Algo::FindIf(Habits, [&](const FHabit& Habit) { return Habit.Cause->Kind == Cause.Kind && Habit.Cause->Element == Cause.Element && Habit.Cause->What == Cause.What; });
                if (Known == Habits.end())
                {
                    Habits.Add({ &Cause, 1 });
                }
                else
                {
                    ++Known->Updates;
                }
            }
        }
        Algo::StableSort(Habits, [](const FHabit& A, const FHabit& B) { return A.Updates > B.Updates; });
        ImGui::SeparatorText(*Format("Most often in the last {} updates", Updates.Num()));
        for (int32 Index = 0; Index < Math::Min(Habits.Num(), kMostHabits); ++Index)
        {
            ImGui::PushID(Index);
            DrawCause(*Habits[Index].Cause, Focus);
            ImGui::SameLine();
            InspectorUI::ColoredText(InspectorUI::Dim, Format("in {}", Habits[Index].Updates));
            ImGui::PopID();
        }
    }

    void FUIInspectorSpeed::DrawCause(const FUITrace::FCause& Cause, FUIInspectorFocus& Focus)
    {
        InspectorUI::ColoredText(InspectorUI::Name, Cause.What.IsEmpty() ? FString(NameOf(Cause.Kind)) : Format("{} {}", NameOf(Cause.Kind), Cause.What));
        ImGui::SameLine();
        Cause.Element != 0 ? InspectorUI::ElementLink(Focus, Cause.Element, Cause.Where) : InspectorUI::Text(Cause.Where);
    }

    void FUIInspectorSpeed::DrawCauses(const FUITrace::FUpdate& Shown, FUIInspectorFocus& Focus)
    {
        ImGui::SeparatorText("What made it necessary");
        if (Shown.Causes.IsEmpty())
        {
            ImGui::TextDisabled("A control or a picture that arrived, without a change to any attribute, class or property.");
        }
        for (int32 Index = 0; Index < Shown.Causes.Num(); ++Index)
        {
            const FUITrace::FCause& Cause = Shown.Causes[Index];
            ImGui::PushID(Index);
            DrawCause(Cause, Focus);
            if (Cause.Times > 1)
            {
                ImGui::SameLine();
                InspectorUI::ColoredText(InspectorUI::Dim, Format("{} times", Cause.Times));
            }
            ImGui::PopID();
        }
        if (Shown.NumOtherCauses > 0)
        {
            InspectorUI::ColoredText(InspectorUI::Dim, Format("and {} more", Shown.NumOtherCauses));
        }
    }

    void FUIInspectorSpeed::DrawCosts(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        ImGui::SeparatorText("Costliest elements since this opened");
        ImGui::TextDisabled("Layout counts text and plain blocks inside towards the element that lays them out.");
        constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings;
        if (!ImGui::BeginTable("##Costs", 5, kFlags, ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 12.0f)))
        {
            return;
        }
        constexpr ImGuiTableColumnFlags kNumber = ImGuiTableColumnFlags_PreferSortDescending;
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_NoSort);
        ImGui::TableSetupColumn("Style", kNumber);
        ImGui::TableSetupColumn("Layout", kNumber);
        ImGui::TableSetupColumn("Paint", kNumber);
        ImGui::TableSetupColumn("All, ms", kNumber | ImGuiTableColumnFlags_DefaultSort);
        ImGui::TableHeadersRow();
        const ImGuiTableSortSpecs* Sorting = ImGui::TableGetSortSpecs();
        const int32 By = Sorting && Sorting->SpecsCount > 0 ? Sorting->Specs[0].ColumnIndex - 1 : int32(EUIWork::Count);
        const bool bAscending = Sorting && Sorting->SpecsCount > 0 && Sorting->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
        const auto KeyOf = [By](const FUITrace::FCost& Cost) { return By >= 0 && By < int32(EUIWork::Count) ? Cost.Milliseconds[By] : Cost.Sum(); };
        TVector<TPair<uint64, const FUITrace::FCost*>> Rows;
        for (const auto& [Handle, Cost] : Context.Trace->GetCosts())
        {
            Rows.Add({ Handle, &Cost });
        }
        Algo::Sort(Rows, [&](const auto& A, const auto& B) { return bAscending ? KeyOf(*A.Value) < KeyOf(*B.Value) : KeyOf(*A.Value) > KeyOf(*B.Value); });
        for (int32 Index = 0; Index < Math::Min(Rows.Num(), kMostCostsShown); ++Index)
        {
            const FUITrace::FCost& Cost = *Rows[Index].Value;
            ImGui::PushID(Index);
            ImGui::TableNextColumn();
            InspectorUI::ElementLink(Focus, Rows[Index].Key, Cost.Where);
            for (int32 Work = 0; Work < int32(EUIWork::Count); ++Work)
            {
                ImGui::TableNextColumn();
                ImGui::Text("%.3f  (%dx)", Cost.Milliseconds[Work], Cost.Times[Work]);
            }
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", Cost.Sum());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void FUIInspectorSpeed::DrawMemory(FUIManager& Manager)
    {
        ImGui::SeparatorText("Pictures and textures of all pages");
        if (FUIRenderer* Renderer = Manager.GetRenderer())
        {
            const FUIRenderer::FUsage Usage = Renderer->GetUsage();
            InspectorUI::Pair("letters", Format("{} textures, {}", Usage.NumGlyphPages, SizeText(Usage.GlyphBytes)));
            InspectorUI::Pair("layers for filters and opacity", Format("{} textures, {}", Usage.NumLayers, SizeText(Usage.LayerBytes)));
        }
        TVector<const FUIImage*> Images;
        Manager.GetResources().ForEachImage([&](const FUIImage& Image) { Images.Add(&Image); });
        Algo::Sort(Images, [](const FUIImage* A, const FUIImage* B) { return A->Size.x * A->Size.y > B->Size.x * B->Size.y; });
        if (!ImGui::TreeNode("##Pictures", "%d pictures", Images.Num()))
        {
            return;
        }
        for (const FUIImage* Image : Images)
        {
            const bool bMissing = Image->Size.x <= 0.0f && !Image->bDrawing;
            InspectorUI::ColoredText(bMissing ? InspectorUI::Wrong : InspectorUI::Name, bMissing ? FString("not found") : Image->bDrawing ? FString("drawing") : Format("{} x {}", Image->Size.x, Image->Size.y));
            ImGui::SameLine();
            InspectorUI::Text(*Image->Path);
        }
        ImGui::TreePop();
    }
}

#endif
