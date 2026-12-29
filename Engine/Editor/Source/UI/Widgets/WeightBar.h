#pragma once

#include "ModuleAPI.h"
#include "imgui.h"

namespace Lumina::EditorWidgets
{
    // A slider from 0 to 1, down to -1 when typed, that reads as a bar filled as far as the weight. A Name is written inside it, ahead of the weight.
    EDITOR_API bool WeightBar(const char* Id, float& Weight, ImU32 Fill, const char* Name = nullptr, ImU32 NameColor = 0);
}
