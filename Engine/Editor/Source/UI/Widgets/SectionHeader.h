#pragma once

#include "ModuleAPI.h"
#include "imgui.h"
#include "Platform/GenericPlatform.h"

namespace Lumina::EditorWidgets
{
    // The bar a section of a panel opens with, a component or a script. Buttons drawn over it take their own clicks.
    EDITOR_API bool SectionHeader(const char* Label, ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_None);

    enum class ESectionAction : uint8
    {
        None,
        Options,
        Remove,
    };

    // The buttons at the end of the bar between BarMin and BarMax. The one that removes the section shows while the bar is hovered, and never without a tooltip.
    EDITOR_API ESectionAction SectionActions(const ImVec2& BarMin, const ImVec2& BarMax, const char* RemoveTooltip);
}
