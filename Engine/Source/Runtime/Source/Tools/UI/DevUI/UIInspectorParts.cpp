#include "RuntimePCH.h"
#include "UIInspectorParts.h"

#if USING(WITH_DEV_UI)

#include "FileSystem/FileSystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "UIInspector.h"

namespace Lumina
{
    void InspectorUI::Text(FStringView Text)
    {
        ImGui::TextUnformatted(Text.GetData(), Text.GetData() + Text.Len());
    }

    void InspectorUI::ColoredText(const ImVec4& Color, FStringView Words)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, Color);
        Text(Words);
        ImGui::PopStyleColor();
    }

    void InspectorUI::Pair(FStringView Title, FStringView Value)
    {
        ColoredText(Name, Title);
        ImGui::SameLine();
        ImGui::TextWrapped("%.*s", Value.Len(), Value.GetData());
    }

    bool InspectorUI::Link(FStringView Words, const ImVec4& Color)
    {
        ColoredText(Color, Words);
        if (!ImGui::IsItemHovered())
        {
            return false;
        }
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(Min.x, Max.y), Max, ImGui::GetColorU32(Color));
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        return ImGui::IsItemClicked();
    }

    void InspectorUI::SourceLink(const FUIInspectorFocus& Focus, FStringView Path, int32 Line)
    {
        const FStringView File = VFS::FileName(Path);
        const bool bPressed = Link(Line > 0 ? Format("{}:{}", File, Line) : FString(File), Source);
        ImGui::SetItemTooltip("%.*s", Path.Len(), Path.GetData());
        if (bPressed)
        {
            OpenSource(Focus, Path, Line);
        }
    }

    void InspectorUI::OpenSource(const FUIInspectorFocus& Focus, FStringView Path, int32 Line)
    {
        if (Focus.OpenSource)
        {
            Focus.OpenSource(Path, Line);
        }
        else
        {
            Platform::OpenSourceFile(UTF8_TO_TCHAR(*VFS::ResolvePath(Path)), Line);
        }
    }

    void InspectorUI::ElementLink(FUIInspectorFocus& Focus, uint64 Element, FStringView Text)
    {
        if (Link(Text, Element != 0 && Element == Focus.Chosen ? Name : ImGui::GetStyleColorVec4(ImGuiCol_Text)))
        {
            Focus.Choose(Element);
        }
        if (ImGui::IsItemHovered())
        {
            Focus.Pointed = Element;
        }
    }

    bool InspectorUI::Edit(const char* Label, FString& Text, float Width, ImGuiInputTextFlags Flags)
    {
        constexpr int32 kCapacity = 1024;
        char Buffer[kCapacity];
        const FStringView Start = Text.View().Left(kCapacity - 1);
        Memory::Memcpy(Buffer, Start.GetData(), Start.Len());
        Buffer[Start.Len()] = 0;
        ImGui::SetNextItemWidth(Width);
        const bool bChanged = ImGui::InputText(Label, Buffer, sizeof(Buffer), Flags);
        // What was too long to show must not be cut off for good.
        if (!bChanged || Start.Len() < Text.Len())
        {
            return false;
        }
        Text = FString(Buffer);
        return true;
    }

    bool InspectorUI::Chip(FStringView Label, bool bOn)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, bOn ? EditorColors::WithAlpha(EditorColors::Accent(), 0.45f) : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        ImGui::PushStyleColor(ImGuiCol_Text, bOn ? EditorColors::TextPrimary() : EditorColors::TextMuted());
        const bool bPressed = ImGui::Button(*FString(Label));
        ImGui::PopStyleColor(2);
        return bPressed;
    }

    bool InspectorUI::Section(const char* Label, bool bOpen)
    {
        return ImGui::CollapsingHeader(Label, bOpen ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
    }

    void InspectorUI::Swatch(FStringView Text)
    {
        FUIColor Color;
        const bool bColor = Text.StartsWith("#") || Text.StartsWith("rgb") || Text.StartsWith("hsl");
        if (!bColor || !UIStyle::ParseColor(Text, Color))
        {
            return;
        }
        const float Side = ImGui::GetTextLineHeight() * 0.8f;
        const ImVec2 At = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(Side, ImGui::GetTextLineHeight()));
        const ImVec2 From(At.x, At.y + (ImGui::GetTextLineHeight() - Side) * 0.5f);
        const ImVec2 To(From.x + Side, From.y + Side);
        ImGui::GetWindowDrawList()->AddRectFilled(From, To, IM_COL32(Color.R, Color.G, Color.B, Color.A));
        ImGui::GetWindowDrawList()->AddRect(From, To, ImGui::GetColorU32(Dim));
        ImGui::SameLine();
    }

    void InspectorUI::Wrap(float NextWidth)
    {
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < NextWidth)
        {
            ImGui::NewLine();
        }
    }
}

#endif
