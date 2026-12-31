#include "RuntimePCH.h"
#include "UIInspector.h"

#if USING(WITH_DEV_UI)

#include "Containers/Algorithm.h"
#include "FileSystem/FileSystem.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Core/UIAnimation.h"
#include "UI/Core/UIBindings.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIResources.h"
#include "UIInspectorParts.h"

#include <imgui.h>

namespace Lumina
{
    namespace
    {
        constexpr ImU32 kBoxBands[] = { IM_COL32(246, 178, 107, 90), IM_COL32(255, 229, 153, 90), IM_COL32(147, 196, 125, 90), IM_COL32(111, 168, 220, 110) };

        NODISCARD FString ValueText(const FUIPropertyDecl& Decl)
        {
            const bool bAsWritten = Decl.Value.Data && !Decl.Value.Data->Written.IsEmpty();
            return Format("{}{}", bAsWritten ? Decl.Value.Data->Written : UIStyle::ToText(Decl.Prop, Decl.Value), Decl.bImportant ? " !important" : "");
        }

        enum class EFieldChange : uint8 { None, Typed, Removed };

        bool BeginFields(const char* Label)
        {
            if (!ImGui::BeginTable(Label, 3, ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_SizingFixedFit))
            {
                return false;
            }
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Remove", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
            return true;
        }

        // One row of a table from BeginFields.
        EFieldChange Field(FStringView Name, FString& Value)
        {
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            InspectorUI::ColoredText(InspectorUI::Name, Name);
            ImGui::TableNextColumn();
            InspectorUI::Swatch(Value);
            const bool bTyped = InspectorUI::Edit("##Value", Value, -1.0f);
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            const bool bRemoved = ImGui::Button(LE_ICON_CLOSE);
            ImGui::PopStyleColor(2);
            ImGui::SetItemTooltip("Take it off");
            return bRemoved ? EFieldChange::Removed : bTyped ? EFieldChange::Typed : EFieldChange::None;
        }

        // Where an element got one of its values from.
        struct FValueOrigin
        {
            FString                         What;
            const FUIStyleSet::FActiveRule* Rule = nullptr;
            // The ancestor it came down from.
            const FUIElement*               From = nullptr;
            bool                            bSet = false;
        };

        FValueOrigin FindOrigin(const FUIElement& Element, EUIProp Prop)
        {
            const auto Sets = [Prop](const FUIPropertyDecl& Decl) { return Decl.Prop == Prop; };
            if (Element.Animation && Algo::AnyOf(Element.Animation->Tracks, [Prop](const FUITrack& Track) { return Track.Prop == Prop; }))
            {
                return { .What = "moving there", .bSet = true };
            }
            const FUIStyleSet::FActiveRule* Strongest = nullptr;
            bool bImportant = false;
            const TSharedPtr<const FUIStyleSet> Styles = Element.Document ? Element.Document->Styles : nullptr;
            for (int32 Index = Styles && Element.Definition ? Element.Definition->Rules.Num() - 1 : -1; Index >= 0; --Index)
            {
                const FUIStyleSet::FActiveRule& Rule = Styles->GetRule(Element.Definition->Rules[Index]);
                const FUIPropertyDecl* Found = Algo::FindIf(*Rule.Decls, Sets);
                if (Found != Rule.Decls->end() && (!Strongest || (Found->bImportant && !bImportant)))
                {
                    Strongest = &Rule;
                    bImportant = Found->bImportant;
                }
            }
            if (Algo::AnyOf(Element.Inline, Sets) && !bImportant)
            {
                return { .What = "set on the element", .bSet = true };
            }
            if (Strongest)
            {
                return { .What = Strongest->Rule->Written, .Rule = Strongest, .bSet = true };
            }
            if (UIStyle::IsInherited(Prop) && Element.Parent)
            {
                FValueOrigin Above = FindOrigin(*Element.Parent, Prop);
                Above.From = Above.From || !Above.bSet ? Above.From : Element.Parent;
                return Above;
            }
            return { .What = "nothing sets it" };
        }

        void DrawSides(ImDrawList& List, ImVec2 From, ImVec2 To, float Band, FStringView Name, const float (&Sides)[4])
        {
            const ImU32 Ink = ImGui::GetColorU32(ImGuiCol_Text);
            List.AddText(ImVec2(From.x + 4.0f, From.y + 1.0f), Ink, Name.GetData(), Name.GetData() + Name.Len());
            const auto Number = [&](float Value, ImVec2 Middle)
            {
                const FString Shown = Value == 0.0f ? FString("0") : Format("{:.5g}", Value);
                const ImVec2 Extent = ImGui::CalcTextSize(*Shown);
                List.AddText(ImVec2(Middle.x - Extent.x * 0.5f, Middle.y - Extent.y * 0.5f), Ink, *Shown);
            };
            const ImVec2 Middle((From.x + To.x) * 0.5f, (From.y + To.y) * 0.5f);
            Number(Sides[UITop], ImVec2(Middle.x, From.y + Band * 0.5f));
            Number(Sides[UIRight], ImVec2(To.x - Band * 0.75f, Middle.y));
            Number(Sides[UIBottom], ImVec2(Middle.x, To.y - Band * 0.5f));
            Number(Sides[UILeft], ImVec2(From.x + Band * 0.75f, Middle.y));
        }
    }

    void FUIInspectorDetails::HoldStates(FUIContext& Context) const
    {
        for (const FHeld& Entry : Held)
        {
            FUIElement* Element = Context.Resolve(Entry.Element);
            for (uint32 Bit = 0; Element && Bit < 16; ++Bit)
            {
                if (Entry.States & 1u << Bit)
                {
                    Element->SetPseudo(EUIPseudo(1u << Bit), true);
                }
            }
        }
    }

    void FUIInspectorDetails::ReleaseStates(FUIContext& Context)
    {
        for (const FHeld& Entry : Held)
        {
            FUIElement* Element = Context.Resolve(Entry.Element);
            for (uint32 Bit = 0; Element && Bit < 16; ++Bit)
            {
                if (Entry.States & 1u << Bit)
                {
                    Element->SetPseudo(EUIPseudo(1u << Bit), false);
                }
            }
        }
        Held.Reset();
    }

    void FUIInspectorDetails::Draw(FUIContext& Context, FUIInspectorFocus& Focus)
    {
        FUIElement* Element = Context.Resolve(Focus.Chosen);
        if (!Element)
        {
            ImGui::TextDisabled("Choose an element in the tree or on the picture.");
            return;
        }
        if (Shown != Focus.Chosen)
        {
            Shown = Focus.Chosen;
            ClassesOff.Reset();
            CommandProblem.Reset();
        }
        DrawHeader(*Element, Focus);
        if (!ImGui::BeginTabBar("##Sides"))
        {
            return;
        }
        // Each keeps its own place, so that looking at a value does not lose the rule.
        const auto Tab = [&](const char* Name, auto&& DrawInside)
        {
            if (ImGui::BeginTabItem(Name))
            {
                if (ImGui::BeginChild("##Inside"))
                {
                    DrawInside();
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        };
        Tab("Styles", [&] { DrawStyles(*Element, Focus); });
        Tab("Box", [&] { DrawBox(*Element); });
        Tab("Values", [&] { DrawValues(*Element, Focus); });
        Tab("Data", [&] { DrawData(*Element); });
        ImGui::EndTabBar();
    }

    void FUIInspectorDetails::DrawHeader(FUIElement& Element, FUIInspectorFocus& Focus)
    {
        TVector<const FUIElement*, 16> Chain;
        for (const FUIElement* Above = &Element; Above; Above = Above->Parent)
        {
            Chain.Add(Above);
        }
        for (int32 Index = Chain.Num() - 1; Index >= 0; --Index)
        {
            const FString Name = Chain[Index]->Describe();
            if (Index < Chain.Num() - 1)
            {
                InspectorUI::Wrap(ImGui::CalcTextSize(*Name).x + ImGui::CalcTextSize("> ").x);
                InspectorUI::ColoredText(InspectorUI::Dim, ">");
                ImGui::SameLine();
            }
            InspectorUI::ElementLink(Focus, Chain[Index]->Handle, Name);
        }
        const FUITrace::FCost* Cost = Element.Context.Trace ? Element.Context.Trace->GetCosts().Find(Element.Handle) : nullptr;
        const FUITrace::FCost None;
        const FUITrace::FCost& Spent = Cost ? *Cost : None;
        InspectorUI::ColoredText(InspectorUI::Dim, Format("styled {}, laid out {}, painted {} times, {:.3f} ms in all", Spent.Times[int32(EUIWork::Style)], Spent.Times[int32(EUIWork::Layout)],
            Spent.Times[int32(EUIWork::Paint)], Spent.Sum()));
        if (const FUISource& Source = Element.FindWritten().Written; Source.Line > 0)
        {
            InspectorUI::ColoredText(InspectorUI::Dim, "written in");
            ImGui::SameLine();
            InspectorUI::SourceLink(Focus, *Source.Path, Source.Line);
        }
    }

    void FUIInspectorDetails::DrawStyles(FUIElement& Element, const FUIInspectorFocus& Focus)
    {
        DrawClasses(Element, Focus);
        DrawStates(Element);
        if (InspectorUI::Section("Set on this element"))
        {
            DrawOwnProperties(Element, Focus);
        }
        if (InspectorUI::Section("Rules, strongest first"))
        {
            DrawRules(Element, Focus);
        }
        if (InspectorUI::Section("Attributes"))
        {
            DrawAttributes(Element, Focus);
        }
        ImGui::Spacing();
        const bool bKeeps = Focus.Keeps(Element);
        const char* Fate = bKeeps ? "Changes made here are written into the code." : Focus.Keep ? "This is not written in this file, so changes made here are only tried out." : "Changes made here last until the page is loaded again.";
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", Fate);
        ImGui::PopStyleColor();
    }

    void FUIInspectorDetails::DrawStates(FUIElement& Element)
    {
        int32 At = Held.IndexOfByPredicate([&](const FHeld& Entry) { return Entry.Element == Element.Handle; });
        for (uint32 Bit = 0; Bit < 16; ++Bit)
        {
            const EUIPseudo State = EUIPseudo(1u << Bit);
            const FStringView Name = FUIStyleSheet::NameOf(State);
            if (Name.IsEmpty())
            {
                continue;
            }
            const FString Label = Format(":{}", Name);
            if (Bit > 0)
            {
                InspectorUI::Wrap(ImGui::CalcTextSize(*Label).x + ImGui::GetStyle().FramePadding.x * 2.0f);
            }
            const bool bHeld = At >= 0 && (Held[At].States & uint16(State));
            const bool bOn = Element.HasPseudo(State);
            if (InspectorUI::Chip(Label, bOn))
            {
                if (At < 0)
                {
                    At = Held.Num();
                    Held.Add({ Element.Handle, 0 });
                }
                Held[At].States = uint16(bOn ? Held[At].States & ~uint16(State) : Held[At].States | uint16(State));
                Element.SetPseudo(State, !bOn);
            }
            if (bHeld)
            {
                ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetColorU32(InspectorUI::Source), ImGui::GetStyle().FrameRounding);
            }
            ImGui::SetItemTooltip(bHeld ? "Held on, whatever the mouse does. Press it to let go." : "Press it to hold this state on, whatever the mouse does.");
        }
    }

    void FUIInspectorDetails::DrawClasses(FUIElement& Element, const FUIInspectorFocus& Focus)
    {
        TVector<FName> Known(Element.Classes.GetData(), Element.Classes.GetData() + Element.Classes.Num());
        for (const FName Name : ClassesOff)
        {
            Known.AddUnique(Name);
        }
        for (const FName Name : Known)
        {
            const bool bOn = Element.HasClass(Name);
            const FString Label = Format(".{}", UIMarkup::LowerName(Name));
            if (InspectorUI::Chip(Label, bOn))
            {
                Element.SetClass(Name, !bOn);
                Focus.Changed(Element, FUIInspectorEdit::EKind::Class, Label.View().RightChop(1), bOn ? TOptional<FStringView>() : FStringView());
                ClassesOff.AddUnique(Name);
            }
            ImGui::SetItemTooltip("Press it to take the class off or put it back.");
            InspectorUI::Wrap(ImGui::GetFontSize() * 7.0f);
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
        if (ImGui::InputTextWithHint("##NewClass", "Add a class", NewClass, sizeof(NewClass), ImGuiInputTextFlags_EnterReturnsTrue) && NewClass[0] != 0)
        {
            Element.SetClass(FName(NewClass), true);
            Focus.Changed(Element, FUIInspectorEdit::EKind::Class, NewClass, FStringView());
            NewClass[0] = 0;
        }
    }

    void FUIInspectorDetails::DrawAttributes(FUIElement& Element, const FUIInspectorFocus& Focus)
    {
        FName Gone;
        TOptional<FUIAttribute> Changed;
        if (BeginFields("##Attributes"))
        {
            for (int32 Index = 0; Index < Element.Attributes.Num(); ++Index)
            {
                const FUIAttribute& Attribute = Element.Attributes[Index];
                // Both have a part of their own.
                if (Attribute.Name == Element.Context.Resources.Names.Class || Attribute.Name == Element.Context.Resources.Names.Style)
                {
                    continue;
                }
                ImGui::PushID(Index);
                FString Name(*Attribute.Name);
                Name.ToLower();
                FString Value = Attribute.Value;
                const EFieldChange Change = Field(Name, Value);
                if (Change == EFieldChange::Removed)
                {
                    Gone = Attribute.Name;
                }
                else if (Change == EFieldChange::Typed)
                {
                    Changed = FUIAttribute{ Attribute.Name, Value };
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (!Gone.IsNone())
        {
            Focus.Changed(Element, FUIInspectorEdit::EKind::Attribute, UIMarkup::LowerName(Gone), {});
            Element.RemoveAttribute(Gone);
        }
        if (Changed)
        {
            Focus.Changed(Element, FUIInspectorEdit::EKind::Attribute, UIMarkup::LowerName(Changed->Name), Changed->Value.View());
            Element.SetAttribute(Changed->Name, Changed->Value);
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##NewAttribute", "Add an attribute, such as src=logo.png", NewAttribute, sizeof(NewAttribute), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            const FStringView Written(NewAttribute);
            const int32 Equals = Written.Find('=');
            const FStringView Name = (Equals < 0 ? Written : Written.Left(Equals)).TrimStartAndEnd();
            if (!Name.IsEmpty())
            {
                const FStringView Value = Equals < 0 ? FStringView() : Written.Mid(Equals + 1).TrimStartAndEnd();
                Focus.Changed(Element, FUIInspectorEdit::EKind::Attribute, Name, Value);
                Element.SetAttribute(FName(Name), Value);
                NewAttribute[0] = 0;
            }
        }
    }

    void FUIInspectorDetails::DrawOwnProperties(FUIElement& Element, const FUIInspectorFocus& Focus)
    {
        TOptional<FUIPropertyDecl> Gone;
        TVector<FUIPropertyDecl> Changed;
        const FName File = Element.Document ? Element.Document->Path : FName();
        if (BeginFields("##Own"))
        {
            for (int32 Index = 0; Index < Element.Inline.Num(); ++Index)
            {
                const FUIPropertyDecl& Decl = Element.Inline[Index];
                ImGui::PushID(Index);
                FString Value = ValueText(Decl);
                const EFieldChange Change = Field(Decl.GetName(), Value);
                if (Change == EFieldChange::Removed)
                {
                    Gone = Decl;
                }
                else if (Change == EFieldChange::Typed && UIStyle::ParseDeclaration(Decl.GetName(), Value, Changed, File))
                {
                    Focus.Changed(Element, FUIInspectorEdit::EKind::Property, Decl.GetName(), Value.View());
                }
                else if (Change == EFieldChange::Typed)
                {
                    Changed.Reset();
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (Gone)
        {
            Focus.Changed(Element, FUIInspectorEdit::EKind::Property, Gone->GetName(), {});
            Element.RemoveProperty(*Gone);
        }
        for (const FUIPropertyDecl& Decl : Changed)
        {
            Element.SetProperty(Decl);
        }

        const FStringView Typed = FStringView(NewProperty).TrimStartAndEnd();
        const FStringView Written = Typed.EndsWith(";") ? Typed.Left(Typed.Len() - 1) : Typed;
        const int32 Colon = Written.Find(':');
        TVector<FUIPropertyDecl> Parsed;
        const bool bMakesSense = Colon > 0 && UIStyle::ParseDeclaration(Written.Left(Colon).TrimStartAndEnd(), Written.Mid(Colon + 1).TrimStartAndEnd(), Parsed, File);
        const bool bWrong = Colon > 0 && !bMakesSense;
        ImGui::PushStyleColor(ImGuiCol_Text, bWrong ? InspectorUI::Wrong : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGui::SetNextItemWidth(-1.0f);
        const bool bDone = ImGui::InputTextWithHint("##NewProperty", "Add a property, such as width: 200dp", NewProperty, sizeof(NewProperty), ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleColor();
        if (bDone && bMakesSense)
        {
            for (const FUIPropertyDecl& Decl : Parsed)
            {
                Element.SetProperty(Decl);
            }
            Focus.Changed(Element, FUIInspectorEdit::EKind::Property, Written.Left(Colon).TrimStartAndEnd(), Written.Mid(Colon + 1).TrimStartAndEnd());
            NewProperty[0] = 0;
        }
        if (!Element.Inline.IsEmpty() && ImGui::SmallButton("Copy as a rule"))
        {
            FString Rule = Format("{}\n{{\n", Element.Describe());
            for (const FUIPropertyDecl& Decl : Element.Inline)
            {
                Rule.Append(Format("    {}: {};\n", Decl.GetName(), ValueText(Decl)));
            }
            Rule.Append("}\n");
            ImGui::SetClipboardText(*Rule);
        }
    }

    void FUIInspectorDetails::DrawRules(FUIElement& Element, const FUIInspectorFocus& Focus)
    {
        const TSharedPtr<const FUIStyleSet> Styles = Element.Document ? Element.Document->Styles : nullptr;
        TVector<const FUIStyleSet::FActiveRule*> Rules;
        for (int32 Index = Styles && Element.Definition ? Element.Definition->Rules.Num() - 1 : -1; Index >= 0; --Index)
        {
            Rules.Add(&Styles->GetRule(Element.Definition->Rules[Index]));
        }
        // The element's own are ahead of every rule.
        const auto DeclsOf = [&](int32 Group) -> const TVector<FUIPropertyDecl>& { return Group < 0 ? Element.Inline : *Rules[Group]->Decls; };
        const auto IsBeaten = [&](int32 Group, int32 At)
        {
            const FUIPropertyDecl& Decl = DeclsOf(Group)[At];
            for (int32 Other = -1; Other < Rules.Num(); ++Other)
            {
                for (int32 Index = 0; Index < DeclsOf(Other).Num(); ++Index)
                {
                    const FUIPropertyDecl& Against = DeclsOf(Other)[Index];
                    const bool bAhead = Other < Group || (Other == Group && Index > At);
                    if (Against.SetsSame(Decl) && (Against.bImportant != Decl.bImportant ? Against.bImportant : bAhead))
                    {
                        return true;
                    }
                }
            }
            return false;
        };
        TOptional<FUIPropertyDecl> Taken;
        for (int32 Group = 0; Group < Rules.Num(); ++Group)
        {
            const FUIStyleSet::FActiveRule& Rule = *Rules[Group];
            if (Rule.Decls->IsEmpty())
            {
                continue;
            }
            ImGui::PushID(Group);
            const FString Place = Format("{}:{}", VFS::FileName(*Rule.Sheet->Path), Rule.Rule->Line);
            InspectorUI::ColoredText(EditorColors::TextPrimary(), Rule.Rule->Written);
            InspectorUI::Wrap(ImGui::CalcTextSize(*Place).x);
            ImGui::SetCursorPosX(Math::Max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(*Place).x));
            InspectorUI::SourceLink(Focus, *Rule.Sheet->Path, Rule.Rule->Line);
            ImGui::Indent();
            for (int32 Index = 0; Index < Rule.Decls->Num(); ++Index)
            {
                const FUIPropertyDecl& Decl = (*Rule.Decls)[Index];
                const FString Value = ValueText(Decl);
                const bool bBeaten = IsBeaten(Group, Index);
                ImGui::PushID(Index);
                ImGui::BeginGroup();
                InspectorUI::ColoredText(bBeaten ? InspectorUI::Dim : InspectorUI::Name, Format("{}:", Decl.GetName()));
                ImGui::SameLine();
                InspectorUI::Swatch(Value);
                InspectorUI::ColoredText(bBeaten ? InspectorUI::Dim : EditorColors::TextPrimary(), Value);
                ImGui::EndGroup();
                const ImVec2 From = ImGui::GetItemRectMin();
                const ImVec2 To = ImGui::GetItemRectMax();
                if (bBeaten)
                {
                    const float Middle = (From.y + To.y) * 0.5f;
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(From.x, Middle), ImVec2(To.x, Middle), ImGui::GetColorU32(InspectorUI::Dim));
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(From.x, To.y), To, ImGui::GetColorU32(InspectorUI::Name));
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                }
                if (ImGui::IsItemClicked())
                {
                    Taken = Decl;
                }
                ImGui::SetItemTooltip(bBeaten ? "A stronger rule wins over it. Click to set it on this element instead." : "Click to change it on this element.");
                ImGui::PopID();
            }
            ImGui::Unindent();
            ImGui::Separator();
            ImGui::PopID();
        }
        if (Taken)
        {
            Element.SetProperty(*Taken);
            Focus.Changed(Element, FUIInspectorEdit::EKind::Property, Taken->GetName(), ValueText(*Taken).View());
        }
    }

    void FUIInspectorDetails::DrawBox(const FUIElement& Element)
    {
        const FUIBox& Box = Element.Box;
        const float Band = ImGui::GetTextLineHeight() * 1.5f;
        constexpr float kWidest = 420.0f;
        const float Width = Math::Clamp(ImGui::GetContentRegionAvail().x, Band * 9.0f, kWidest);
        const float Height = Band * 7.5f;
        const ImVec2 From = ImGui::GetCursorScreenPos();
        ImDrawList& List = *ImGui::GetWindowDrawList();
        const auto Inset = [&](int32 Level, bool bEnd)
        {
            const float Across = Band * 1.5f * float(Level);
            const float Down = Band * float(Level);
            return bEnd ? ImVec2(From.x + Width - Across, From.y + Height - Down) : ImVec2(From.x + Across, From.y + Down);
        };
        for (int32 Level = 0; Level < 4; ++Level)
        {
            List.AddRectFilled(Inset(Level, false), Inset(Level, true), kBoxBands[Level]);
            List.AddRect(Inset(Level, false), Inset(Level, true), ImGui::GetColorU32(InspectorUI::Dim));
        }
        DrawSides(List, Inset(0, false), Inset(0, true), Band, "margin", Box.Margin);
        DrawSides(List, Inset(1, false), Inset(1, true), Band, "border", Box.Border);
        DrawSides(List, Inset(2, false), Inset(2, true), Band, "padding", Box.Padding);
        const FString Content = Format("{:.5g} x {:.5g}", Box.Content.x, Box.Content.y);
        const ImVec2 Extent = ImGui::CalcTextSize(*Content);
        List.AddText(ImVec2(From.x + (Width - Extent.x) * 0.5f, From.y + (Height - Extent.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), *Content);
        ImGui::Dummy(ImVec2(Width, Height));

        const FVector2 Outer = Box.BorderSize();
        const FVector2 Whole = Element.ScrollSize();
        const auto Number = [](FVector2 Value, const char* Between) { return Format("{:.6g}{}{:.6g}", Value.x, Between, Value.y); };
        InspectorUI::Pair("size with border", Number(Outer, " x "));
        InspectorUI::Pair("place on the page", Number(Element.Absolute, ", "));
        InspectorUI::Pair("measured from", Element.OffsetParent ? Element.OffsetParent->Describe() : FString("the page"));
        InspectorUI::Pair("display", Element.ReadProperty("display"));
        InspectorUI::Pair("position", Element.ReadProperty("position"));
        InspectorUI::Pair("wanted size", Format("{} x {}, within {} x {} and {} x {}", Element.ReadProperty("width"), Element.ReadProperty("height"), Element.ReadProperty("min-width"), Element.ReadProperty("min-height"),
            Element.ReadProperty("max-width"), Element.ReadProperty("max-height")));
        if (Whole != Element.ClientSize())
        {
            InspectorUI::Pair("scrolled", Format("{} of {}", Number(Element.ScrollOffset, ", "), Number(Whole - Element.ClientSize(), ", ")));
        }
        InspectorUI::Pair("orders its own insides", Element.bOwnStack ? "yes" : "no");
        InspectorUI::Pair("transformed", Element.Transform ? "yes" : "no");
        if (const TVector<FUIClipArea>* Clips = Element.Document ? &Element.Document->Clips : nullptr; Clips && Clips->IsValidIndex(Element.Clip) && Element.Clip > 0)
        {
            const FVector4& Rect = (*Clips)[Element.Clip].Rect;
            InspectorUI::Pair("cut off at", Format("{:.6g}, {:.6g} to {:.6g}, {:.6g}", Rect.x, Rect.y, Rect.z, Rect.w));
        }
        if (Element.Font)
        {
            InspectorUI::Pair("text", Format("{} at {:.4g} px, lines {:.4g} px apart", Element.ReadProperty("font-family"), Element.Style.Font.Size, Element.Style.Font.LineHeight));
        }
    }

    void FUIInspectorDetails::DrawValues(const FUIElement& Element, FUIInspectorFocus& Focus)
    {
        ImGui::Checkbox("Only what is set", &bOnlySet);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##Filter", "Filter", Filter, sizeof(Filter));
        const FStringView Wanted(Filter);
        if (!ImGui::BeginTable("##Values", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
        {
            return;
        }
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Value");
        ImGui::TableSetupColumn("Comes from");
        ImGui::TableHeadersRow();
        for (uint32 Prop = 0; Prop < kUIPropCount; ++Prop)
        {
            const FStringView Name = UIStyle::PropertyName(EUIProp(Prop));
            if (!Wanted.IsEmpty() && !ContainsIgnoreCase(Name, Wanted))
            {
                continue;
            }
            const FValueOrigin Origin = FindOrigin(Element, EUIProp(Prop));
            if (bOnlySet && !Origin.bSet)
            {
                continue;
            }
            ImGui::PushID(int32(Prop));
            ImGui::TableNextColumn();
            InspectorUI::ColoredText(Origin.bSet ? InspectorUI::Name : InspectorUI::Dim, Name);
            ImGui::TableNextColumn();
            const FString Value = UIStyle::ToText(EUIProp(Prop), UIStyle::Read(Element.Style, EUIProp(Prop)));
            InspectorUI::Swatch(Value);
            ImGui::TextWrapped("%s", *Value);
            ImGui::TableNextColumn();
            if (Origin.From)
            {
                InspectorUI::ColoredText(InspectorUI::Dim, "inherited from");
                ImGui::SameLine();
                InspectorUI::ElementLink(Focus, Origin.From->Handle, Origin.From->Describe());
            }
            if (Origin.Rule)
            {
                InspectorUI::Text(Origin.What);
                ImGui::SameLine();
                InspectorUI::SourceLink(Focus, *Origin.Rule->Sheet->Path, Origin.Rule->Rule->Line);
            }
            else
            {
                InspectorUI::ColoredText(InspectorUI::Dim, Origin.What);
            }
            ImGui::PopID();
        }
        if (Element.Variables)
        {
            for (const TPair<FName, FString>& Variable : Element.Variables->Values)
            {
                if (Wanted.IsEmpty() || ContainsIgnoreCase(FStringView(*Variable.Key), Wanted))
                {
                    ImGui::TableNextColumn();
                    InspectorUI::ColoredText(InspectorUI::Name, *Variable.Key);
                    ImGui::TableNextColumn();
                    InspectorUI::Swatch(Variable.Value);
                    ImGui::TextWrapped("%s", *Variable.Value);
                    ImGui::TableNextColumn();
                    InspectorUI::ColoredText(InspectorUI::Dim, "variable");
                }
            }
        }
        ImGui::EndTable();
    }

    void FUIInspectorDetails::DrawData(FUIElement& Element)
    {
        FUIModels& Models = *Element.Context.Models;
        const TSharedPtr<FUIModel> Model = Models.ModelOf(Element);
        InspectorUI::Pair("data model", Model ? FStringView(*Model->GetName()) : FStringView("none"));
        TVector<TPair<FString, FString>> Names;
        Models.DescribeNames(Element, Names);
        for (const TPair<FString, FString>& Entry : Names)
        {
            InspectorUI::Pair(Entry.Key, Format("is {}", Entry.Value));
        }

        TVector<FUIReading> Readings;
        Models.Describe(Element, Readings);
        for (const FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
        {
            if (Child->bText)
            {
                Models.Describe(*Child, Readings);
            }
        }
        if (!Readings.IsEmpty() && ImGui::BeginTable("##Readings", 3, ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
        {
            ImGui::TableSetupColumn("Attribute");
            ImGui::TableSetupColumn("Written");
            ImGui::TableSetupColumn("Shows");
            ImGui::TableHeadersRow();
            for (const FUIReading& Reading : Readings)
            {
                ImGui::TableNextColumn();
                InspectorUI::ColoredText(InspectorUI::Name, Reading.Attribute);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", *Reading.Written);
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", *Reading.Shows);
            }
            ImGui::EndTable();
        }

        ImGui::SeparatorText("Listens for");
        TVector<FUIContext::FListening> Listening;
        Element.Context.GatherListeners(Element, Listening);
        if (Listening.IsEmpty())
        {
            ImGui::TextDisabled("nothing");
        }
        for (const FUIContext::FListening& Entry : Listening)
        {
            const FString Written(Element.Attribute(FName(Format("data-event-{}", Entry.Event))));
            const FString On(Element.Attribute(FName(Format("on{}", Entry.Event))));
            InspectorUI::Pair(*Entry.Event, Format("{}{}", !Written.IsEmpty() ? FStringView(Written) : !On.IsEmpty() ? FStringView(On) : FStringView("from code"), Entry.bCapture ? ", before anything inside" : ""));
        }

        if (!Model)
        {
            return;
        }
        ImGui::SeparatorText("Ask and run");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##Question", "An expression, such as Health / MaxHealth", Question, sizeof(Question));
        if (Question[0] != 0)
        {
            FUIData Answer;
            FString Problem;
            const bool bKnown = Models.Evaluate(Element, Question, false, Answer, Problem);
            InspectorUI::ColoredText(bKnown ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : InspectorUI::Wrong, bKnown ? Answer.AsText() : Problem);
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##Commands", "Commands to run with Enter, such as Buy(3); Open = false", Commands, sizeof(Commands), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            FUIData Unused;
            CommandProblem.Reset();
            std::ignore = Models.Evaluate(Element, Commands, true, Unused, CommandProblem);
        }
        if (!CommandProblem.IsEmpty())
        {
            InspectorUI::ColoredText(InspectorUI::Wrong, CommandProblem);
        }
    }
}

#endif
