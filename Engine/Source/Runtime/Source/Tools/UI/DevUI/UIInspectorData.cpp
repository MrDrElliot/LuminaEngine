#include "RuntimePCH.h"
#include "UIInspector.h"

#if USING(WITH_DEV_UI)

#include "Containers/Algorithm.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Core/UIBindings.h"
#include "UI/Core/UIContext.h"
#include "UIInspectorParts.h"

#include <imgui.h>

namespace Lumina
{
    namespace
    {
        constexpr int32 kMostRowsShown = 200;
        // Where the values start, so that they stand under each other.
        constexpr float kValueColumn = 220.0f;

        // Sent all the time while the mouse moves, which hides everything else.
        constexpr FStringView kMoves[] = { "mousemove", "mouseover", "mouseout", "dragmove", "dragover", "dragout" };
    }

    void FUIInspectorModels::Draw(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        FUIModels& Models = *Context.Models;
        if (Models.GetModels().IsEmpty())
        {
            ImGui::TextDisabled("These pages have no data models.");
        }
        // A command may add or remove some.
        const TVector<TSharedPtr<FUIModel>> All(Models.GetModels().begin(), Models.GetModels().end());
        for (const TSharedPtr<FUIModel>& Model : All)
        {
            if (!ImGui::TreeNodeEx(Model.Get(), ImGuiTreeNodeFlags_DefaultOpen, "%s", *Model->GetName()))
            {
                continue;
            }
            for (int32 Variable = 0; Variable < Model->NumVariables(); ++Variable)
            {
                ImGui::PushID(Variable);
                DrawReaders(Models, *Model, Variable, Focus);
                ImGui::SameLine();
                TVector<FUIPathStep> Path;
                DrawValue(*Model, Variable, Path, *Model->GetVariableName(Variable));
                ImGui::PopID();
            }
            for (int32 Command = 0; Command < Model->GetCommands().Num(); ++Command)
            {
                ImGui::PushID(Command);
                if (ImGui::SmallButton("Run"))
                {
                    Model->Run(Command, {});
                }
                ImGui::SetItemTooltip("Runs it without arguments. The Data tab of an element runs commands with some.");
                ImGui::SameLine();
                InspectorUI::Text(Format("{}()", Model->GetCommands()[Command]));
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
    }

    void FUIInspectorModels::DrawReaders(const FUIModels& Models, const FUIModel& Model, int32 Variable, FUIInspectorFocus& Focus)
    {
        TVector<FUIElement*> Readers;
        Models.ForEachReader(Model, Variable, [&](FUIElement& Reader) { Readers.AddUnique(Reader.bText && Reader.Parent ? Reader.Parent : &Reader); });
        if (ImGui::Button(*Format("{}###Readers", Readers.Num())))
        {
            ImGui::OpenPopup("##Who");
        }
        ImGui::SetItemTooltip("How many elements show it. Click for which.");
        if (ImGui::BeginPopup("##Who"))
        {
            for (const FUIElement* Reader : Readers)
            {
                ImGui::PushID(Reader);
                InspectorUI::ElementLink(Focus, Reader->Handle, Reader->Describe());
                ImGui::PopID();
            }
            if (Readers.IsEmpty())
            {
                ImGui::TextDisabled("Nothing shows it.");
            }
            ImGui::EndPopup();
        }
    }

    void FUIInspectorModels::DrawValue(FUIModel& Model, int32 Variable, TVector<FUIPathStep>& Path, FStringView Name)
    {
        const int32 Rows = Model.Num(Variable, Path);
        TVector<FName> Members;
        Model.ListMembers(Variable, Path, Members);
        FUIData Value;
        Model.Read(Variable, Path, Value);
        const FString Spelled(Name);
        if (Rows == 0 && Members.IsEmpty())
        {
            const FString Id = Format("{}.{}.{}", Model.GetName(), Variable, Spelled);
            TOptional<FUIData> Wanted;
            ImGui::AlignTextToFramePadding();
            InspectorUI::ColoredText(InspectorUI::Name, Spelled);
            ImGui::SameLine(Math::Max(kValueColumn * ImGuiX::GetUIScale(), ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + ImGui::GetStyle().ItemSpacing.x));
            if (Value.Type == EUIData::None)
            {
                InspectorUI::ColoredText(InspectorUI::Dim, "empty");
                return;
            }
            ImGui::PushID(*Spelled);
            bool bOn = Value.AsBool();
            FString Text = Value.AsText();
            if (Value.Type == EUIData::Bool ? ImGui::Checkbox("##Value", &bOn) : InspectorUI::Edit("##Value", Text, -1.0f))
            {
                Wanted = Value.Type == EUIData::Bool ? FUIData(bOn) : FUIData(Text);
            }
            ImGui::PopID();
            if (Wanted)
            {
                const bool bWritten = Model.Write(Variable, Path, *Wanted);
                Refused = bWritten ? FString() : Id;
                if (bWritten)
                {
                    Model.Touch(Variable);
                }
            }
            if (Refused == Id)
            {
                InspectorUI::ColoredText(InspectorUI::Wrong, "A page cannot change this one");
            }
            return;
        }
        ImGui::PushID(Path.Num());
        const FString Label = Members.IsEmpty() ? Format("{} [{}]", Spelled, Rows) : Spelled;
        if (ImGui::TreeNode(*Spelled, "%s", *Label))
        {
            for (int32 Row = 0; Row < Math::Min(Rows, kMostRowsShown); ++Row)
            {
                Path.Add(FUIPathStep{ .Index = Row });
                DrawValue(Model, Variable, Path, Format("{}", Row));
                Path.RemoveAt(Path.Num() - 1);
            }
            if (Rows > kMostRowsShown)
            {
                ImGui::TextDisabled("%d more", Rows - kMostRowsShown);
            }
            for (const FName Member : Members)
            {
                Path.Add(FUIPathStep{ .Member = Member });
                DrawValue(Model, Variable, Path, *Member);
                Path.RemoveAt(Path.Num() - 1);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    void FUIInspectorEvents::Draw(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        if (!Context.Trace)
        {
            return;
        }
        if (ImGui::SmallButton("Clear"))
        {
            Context.Trace->ForgetEvents();
        }
        ImGui::SameLine();
        ImGui::Checkbox("Pause", &bPaused);
        Context.Trace->bKeepsEvents = !bPaused;
        ImGui::SameLine();
        ImGui::Checkbox("Mouse moves", &bMoves);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##Filter", "Filter by event or element", Filter, sizeof(Filter));
        const FStringView Wanted(Filter);
        if (!ImGui::BeginTable("##Seen", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp))
        {
            return;
        }
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Event");
        ImGui::TableSetupColumn("Sent to");
        ImGui::TableSetupColumn("Heard by");
        ImGui::TableHeadersRow();
        const bool bAtEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
        for (const FUITrace::FEvent& Seen : Context.Trace->GetEvents())
        {
            const bool bMove = Algo::Contains(kMoves, Seen.What.View());
            const bool bAsked = Wanted.IsEmpty() || ContainsIgnoreCase(Seen.What.View(), Wanted) || ContainsIgnoreCase(Seen.Where.View(), Wanted);
            if ((bMove && !bMoves) || !bAsked)
            {
                continue;
            }
            ImGui::PushID(reinterpret_cast<void*>(Seen.Serial));
            ImGui::TableNextColumn();
            InspectorUI::ColoredText(InspectorUI::Dim, Format("{:.2f}", Seen.Time));
            ImGui::TableNextColumn();
            InspectorUI::Text(Seen.Times > 1 ? Format("{}  {} times", Seen.What, Seen.Times) : Seen.What);
            ImGui::TableNextColumn();
            InspectorUI::ElementLink(Focus, Seen.Target, Seen.Where);
            ImGui::TableNextColumn();
            InspectorUI::ColoredText(Seen.NumHeard > 0 ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : InspectorUI::Dim,
                Format("{}{}", Seen.NumHeard == 0 ? FString("nobody") : Seen.NumHeard == 1 ? FString("1 listener") : Format("{} listeners", Seen.NumHeard), Seen.bStopped ? ", stopped there" : ""));
            ImGui::PopID();
        }
        if (bAtEnd)
        {
            ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndTable();
    }
}

#endif
