#include "NetTrafficPanel.h"

#include <implot.h>

#include "Containers/Algorithm.h"
#include "Containers/StaticArray.h"
#include "Containers/StringFormat.h"
#include "Core/Math/Math.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    namespace
    {
        constexpr int32 kUses = static_cast<int32>(ENetTrafficUse::Count);

        // A color each that stays with the use whatever else is on screen, told apart by colorblind readers next to its neighbors in the stack.
        constexpr ImU32 kUseColors[kUses] =
        {
            IM_COL32(0x33, 0x8c, 0xed, 0xff),
            IM_COL32(0xe7, 0x66, 0x24, 0xff),
            IM_COL32(0x00, 0xa8, 0x88, 0xff),
            IM_COL32(0xd2, 0x8e, 0x05, 0xff),
            IM_COL32(0xe2, 0x4d, 0x8b, 0xff),
            IM_COL32(0x0a, 0xac, 0x23, 0xff),
            IM_COL32(0x98, 0x87, 0xef, 0xff),
        };

        struct FWindowChoice
        {
            const char* Label;
            int32       Moments;
        };
        constexpr FWindowChoice kWindows[] = { { "1 s", 2 }, { "5 s", 10 }, { "30 s", 60 }, { "1 min", FNetTraffic::kMoments } };

        // Every ten seconds of the history, as the plot takes them.
        constexpr double      kTimeTicks[]  = { -100.0, -80.0, -60.0, -40.0, -20.0, 0.0 };
        constexpr const char* kTimeLabels[] = { "-50 s", "-40 s", "-30 s", "-20 s", "-10 s", "now" };
        static_assert(FNetTraffic::kMomentSeconds == 0.5 && FNetTraffic::kMoments == 120);

        bool PassesAnywhere(const ImGuiTextFilter& Filter, const FNetTrafficRow& Row)
        {
            return Filter.PassFilter(*Row.Name) || Algo::AnyOf(Row.Rows, [&](const FNetTrafficRow& Child) { return PassesAnywhere(Filter, Child); });
        }

        void NumberCell(FStringView Text)
        {
            ImGui::TableNextColumn();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + Math::Max(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(Text.GetData(), Text.GetData() + Text.Len()).x, 0.0f));
            ImGuiX::TextUnformatted(Text);
        }
    }

    void FNetTrafficPanel::Draw(FNetTraffic& Traffic)
    {
        DrawToolbar(Traffic);

        const int32 Moments = static_cast<int32>(Traffic.GetMoments().Num());
        if (Moments == 0)
        {
            ImGui::TextDisabled("Waiting for the first packets.");
            return;
        }
        const bool bPicked = Picked != Constants::kIndexNone && Picked < Moments;
        View.Last  = bPicked ? Moments - 1 - Picked : Moments - 1;
        View.First = bPicked ? View.Last : Math::Max(Moments - kWindows[Window].Moments, 0);

        const FNetTrafficRow Root    = Traffic.BreakDown(View);
        const double         Seconds = (View.Last - View.First + 1) * FNetTraffic::kMomentSeconds;
        const int32          Players = View.Connection != 0 ? 1 : Math::Max(Traffic.GetConnections().Num(), 1);

        ImGui::Spacing();
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.5f);
        ImGui::TextUnformatted(*NetTraffic::FormatRate(Root.Bits / 8.0 / Seconds));
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        const double Packets = Root.Count / Seconds;
        ImGui::TextDisabled("%s, %.0f packets a second of %.0f bytes%s%s", View.bSent ? "sent" : "received", Packets, Root.Count > 0 ? Root.Bits / 8.0 / Root.Count : 0.0,
            Players > 1 ? *Format(", {} for each of {} players", *NetTraffic::FormatRate(Root.Bits / 8.0 / Seconds / Players), Players) : "",
            bPicked ? *Format(", {:.1f} s before the newest", Picked * FNetTraffic::kMomentSeconds) : "");

        DrawGraph(Traffic);
        DrawTable(Root, Seconds, Players);
    }

    void FNetTrafficPanel::DrawToolbar(FNetTraffic& Traffic)
    {
        if (ImGui::Button(Traffic.bPaused ? LE_ICON_PLAY " Resume" : LE_ICON_PAUSE " Pause"))
        {
            Traffic.bPaused = !Traffic.bPaused;
            if (!Traffic.bPaused) { Picked = Constants::kIndexNone; }
        }
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_DELETE " Clear"))
        {
            Traffic.Clear();
            Picked = Constants::kIndexNone;
        }
        ImGui::SameLine();

        static constexpr const char* kDirections[] = { "Sent", "Received" };
        int32 Direction = View.bSent ? 0 : 1;
        if (ImGuiX::SegmentedControl("##Direction", &Direction, kDirections, 2, 160.0f)) { View.bSent = Direction == 0; }
        ImGui::SameLine();

        static constexpr const char* kGroups[] = { "By message", "By entity", "By player" };
        int32 Group = static_cast<int32>(View.Group);
        if (ImGuiX::SegmentedControl("##Group", &Group, kGroups, 3, 270.0f)) { View.Group = static_cast<ENetTrafficGroup>(Group); }
        ImGui::SameLine();

        const TVector<uint32> Connections = Traffic.GetConnections();
        if (!Connections.Contains(View.Connection)) { View.Connection = 0; }
        ImGui::SetNextItemWidth(120.0f);
        if (ImGui::BeginCombo("##Player", View.Connection == 0 ? "All players" : *Format("Player {}", View.Connection)))
        {
            if (ImGui::Selectable("All players", View.Connection == 0)) { View.Connection = 0; }
            for (const uint32 Connection : Connections)
            {
                if (ImGui::Selectable(*Format("Player {}", Connection), View.Connection == Connection)) { View.Connection = Connection; }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();

        ImGui::SetNextItemWidth(80.0f);
        if (ImGui::BeginCombo("##Window", kWindows[Window].Label))
        {
            for (int32 Index = 0; Index < static_cast<int32>(std::size(kWindows)); ++Index)
            {
                if (ImGui::Selectable(kWindows[Index].Label, Index == Window))
                {
                    Window = Index;
                    Picked = Constants::kIndexNone;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("How long the numbers below are averaged over.");
    }

    void FNetTrafficPanel::DrawGraph(const FNetTraffic& Traffic)
    {
        const TSpan<const FNetTrafficMoment> Moments = Traffic.GetMoments();
        const TSpan<const FNetTrafficKey>    Keys    = Traffic.GetKeys();
        const int32 Count = static_cast<int32>(Moments.Num());

        // Uses first, each with a value a moment, as the plot takes them.
        TVector<double> Rates;
        Rates.SetNum(kUses * Count, 0.0);
        for (int32 Moment = 0; Moment < Count; ++Moment)
        {
            for (const FNetTrafficMoment::FEntry& Entry : Moments[Moment].Entries)
            {
                const FNetTrafficKey& Key = Keys[Entry.Key];
                if (View.Takes(Key)) { Rates[static_cast<int32>(Key.Use) * Count + Moment] += Entry.Tally.Bits / 8.0 / 1024.0 / FNetTraffic::kMomentSeconds; }
            }
        }

        TArray<const char*, kUses> Labels;
        TArray<ImVec4, kUses>      Colors;
        for (int32 Use = 0; Use < kUses; ++Use)
        {
            Labels[Use] = NetTraffic::NameOf(static_cast<ENetTrafficUse>(Use));
            Colors[Use] = ImGui::ColorConvertU32ToFloat4(kUseColors[Use]);
        }
        ImPlotColormap Colormap = ImPlot::GetColormapIndex("NetTraffic");
        if (Colormap == -1) { Colormap = ImPlot::AddColormap("NetTraffic", Colors.GetData(), kUses); }

        ImPlot::PushColormap(Colormap);
        ImPlot::PushStyleVar(ImPlotStyleVar_FitPadding, ImVec2(0.0f, 0.1f));
        if (ImPlot::BeginPlot("##Traffic", ImVec2(-1.0f, ImGui::GetTextLineHeight() * 12.0f), ImPlotFlags_NoTitle | ImPlotFlags_NoMouseText | ImPlotFlags_NoBoxSelect | ImPlotFlags_NoMenus))
        {
            ImPlot::SetupAxes(nullptr, "KB/s", ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_Lock, ImPlotAxisFlags_AutoFit | ImPlotAxisFlags_NoTickMarks);
            ImPlot::SetupAxisLimits(ImAxis_X1, -FNetTraffic::kMoments + 0.5, 0.5, ImPlotCond_Always);
            ImPlot::SetupAxisTicks(ImAxis_X1, kTimeTicks, static_cast<int>(std::size(kTimeTicks)), kTimeLabels);
            ImPlot::SetupLegend(ImPlotLocation_North, ImPlotLegendFlags_Horizontal | ImPlotLegendFlags_Outside | ImPlotLegendFlags_NoMenus);
            ImPlot::PlotBarGroups(Labels.GetData(), Rates.GetData(), kUses, Count, 0.8, 1.0 - Count, ImPlotBarGroupsFlags_Stacked);

            const auto Shade = [&](int32 From, int32 To, ImU32 Color)
            {
                const ImPlotRect Limits = ImPlot::GetPlotLimits();
                ImPlot::PushPlotClipRect();
                ImPlot::GetPlotDrawList()->AddRectFilled(ImPlot::PlotToPixels(1.0 - Count + From - 0.5, Limits.Y.Max), ImPlot::PlotToPixels(1.0 - Count + To + 0.5, Limits.Y.Min), Color);
                ImPlot::PopPlotClipRect();
            };
            Shade(View.First, View.Last, ImGui::GetColorU32(ImGuiCol_Text, 0.08f));

            const int32 Hovered = static_cast<int32>(std::lround(ImPlot::GetPlotMousePos().x)) + Count - 1;
            if (ImPlot::IsPlotHovered() && Hovered >= 0 && Hovered < Count)
            {
                Shade(Hovered, Hovered, ImGui::GetColorU32(ImGuiCol_Text, 0.12f));
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { Picked = Picked == Count - 1 - Hovered ? Constants::kIndexNone : Count - 1 - Hovered; }
                if (ImGui::BeginTooltip())
                {
                    double All = 0.0;
                    for (int32 Use = 0; Use < kUses; ++Use) { All += Rates[Use * Count + Hovered]; }
                    ImGui::Text("%s, %.1f s ago", *NetTraffic::FormatRate(All * 1024.0), (Count - 1 - Hovered) * FNetTraffic::kMomentSeconds);
                    for (int32 Use = 0; Use < kUses; ++Use)
                    {
                        const double Rate = Rates[Use * Count + Hovered];
                        if (Rate <= 0.0) { continue; }
                        ImGui::ColorButton("##Color", Colors[Use], ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(10.0f, 10.0f));
                        ImGui::SameLine();
                        ImGui::Text("%s  %s", Labels[Use], *NetTraffic::FormatRate(Rate * 1024.0));
                    }
                    ImGui::TextDisabled("Click to see only this half second below.");
                    ImGui::EndTooltip();
                }
            }
            ImPlot::EndPlot();
        }
        ImPlot::PopStyleVar();
        ImPlot::PopColormap();
    }

    void FNetTrafficPanel::DrawTable(const FNetTrafficRow& Root, double Seconds, int32 Players)
    {
        Filter.Draw("##Filter", 220.0f);
        if (!Filter.IsActive() && !ImGui::IsItemActive())
        {
            const ImVec2 Corner = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(ImVec2(Corner.x + ImGui::GetStyle().FramePadding.x, Corner.y + ImGui::GetStyle().FramePadding.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), "Filter by name");
        }
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_CONTENT_COPY " Copy")) { ImGui::SetClipboardText(*NetTraffic::Describe(Root, Seconds, 0.0)); }
        ImGui::SetItemTooltip("Copies the whole breakdown as text.");

        constexpr ImGuiTableFlags Flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Hideable;
        if (!ImGui::BeginTable("##Breakdown", 6, Flags))
        {
            return;
        }
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("Rate", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Share", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Times a second", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Bytes each", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Per player", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableHeadersRow();
        for (const FNetTrafficRow& Row : Root.Rows) { DrawRow(Row, Root, Seconds, Players, 0, false); }
        ImGui::EndTable();
    }

    void FNetTrafficPanel::DrawRow(const FNetTrafficRow& Row, const FNetTrafficRow& Root, double Seconds, int32 Players, int32 Depth, bool bParentShown)
    {
        const bool bMatches = bParentShown || Filter.PassFilter(*Row.Name);
        if (!bMatches && !PassesAnywhere(Filter, Row))
        {
            return;
        }

        const auto DrawNumbers = [&](uint64 Bits, uint32 Count)
        {
            const double Bytes = Bits / 8.0;
            NumberCell(NetTraffic::FormatRate(Bytes / Seconds));

            ImGui::TableNextColumn();
            const float  Share  = static_cast<float>(static_cast<double>(Bits) / Math::Max(Root.Bits, uint64(1)));
            const ImVec2 Corner = ImGui::GetCursorScreenPos();
            const ImVec2 Extent(ImGui::GetContentRegionAvail().x * Share, ImGui::GetTextLineHeight());
            ImGui::GetWindowDrawList()->AddRectFilled(Corner, ImVec2(Corner.x + Extent.x, Corner.y + Extent.y), ImGui::GetColorU32(ImGuiCol_Text, 0.15f), 2.0f);
            ImGui::Text("%.1f%%", Share * 100.0f);

            NumberCell(Count > 0 ? Format("{:.1f}", Count / Seconds) : FString("-"));
            NumberCell(Count > 0 ? Format("{:.1f}", Bytes / Count) : FString("-"));
            NumberCell(NetTraffic::FormatRate(Bytes / Seconds / Players));
        };

        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (Depth == 0 && View.Group == ENetTrafficGroup::Message)
        {
            const ImVec2 Corner = ImGui::GetCursorScreenPos();
            const float  Height = ImGui::GetTextLineHeight();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(Corner.x, Corner.y + 2.0f), ImVec2(Corner.x + 4.0f, Corner.y + Height), kUseColors[static_cast<int32>(Row.Use)], 1.0f);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 8.0f);
        }
        ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
        if (Depth == 0)                             { Flags |= ImGuiTreeNodeFlags_DefaultOpen; }
        if (Row.Rows.IsEmpty())                     { Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen; }
        if (Filter.IsActive() && !bMatches)         { ImGui::SetNextItemOpen(true); }
        const bool bOpen = ImGui::TreeNodeEx(*Row.Name, Flags) && !Row.Rows.IsEmpty();
        DrawNumbers(Row.Bits, Row.Count);
        if (!bOpen)
        {
            return;
        }

        for (const FNetTrafficRow& Child : Row.Rows) { DrawRow(Child, Root, Seconds, Players, Depth + 1, bMatches && Filter.IsActive()); }
        if (Row.OwnBits > 0 && !Filter.IsActive())
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TreeNodeEx(NetTraffic::kOwnBits, ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
            DrawNumbers(Row.OwnBits, Row.Count);
            ImGui::PopStyleColor();
        }
        ImGui::TreePop();
    }
}
