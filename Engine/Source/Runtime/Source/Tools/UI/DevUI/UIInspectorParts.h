#pragma once

#include "Containers/StringView.h"
#include "UI/Core/UIStyle.h"

#include <imgui.h>

namespace Lumina
{
    struct FUIInspectorFocus;

    // What the panels of the inspector are put together from.
    namespace InspectorUI
    {
        inline constexpr ImVec4 Dim(0.55f, 0.55f, 0.58f, 1.0f);
        inline constexpr ImVec4 Name(0.60f, 0.80f, 1.00f, 1.0f);
        inline constexpr ImVec4 Source(0.84f, 0.59f, 0.24f, 1.0f);
        inline constexpr ImVec4 Wrong(1.00f, 0.42f, 0.38f, 1.0f);

        void Text(FStringView Text);
        void ColoredText(const ImVec4& Color, FStringView Text);
        void Pair(FStringView Name, FStringView Value);
        // Text that does something when it is pressed.
        bool Link(FStringView Text, const ImVec4& Color);
        void OpenSource(const FUIInspectorFocus& Focus, FStringView Path, int32 Line);
        // The place in a file something was written at, which opens there.
        void SourceLink(const FUIInspectorFocus& Focus, FStringView Path, int32 Line);
        // The name of an element, which chooses it.
        void ElementLink(FUIInspectorFocus& Focus, uint64 Element, FStringView Text);
        // A field for a value that belongs to somebody else. Returns true with every change that was typed.
        bool Edit(const char* Label, FString& Text, float Width, ImGuiInputTextFlags Flags = 0);
        // A label that is lit while it is on. Returns true when it was pressed.
        bool Chip(FStringView Label, bool bOn);
        // The start of a part that folds, open until somebody closes it.
        bool Section(const char* Label, bool bOpen = true);
        // A small square of a color when the text is one, followed by the next item.
        void Swatch(FStringView Text);
        // Puts the next item in the line below when it does not fit into this one.
        void Wrap(float NextWidth);
    }
}
