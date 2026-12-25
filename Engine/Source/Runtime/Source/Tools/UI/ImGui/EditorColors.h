#pragma once

#include "Config/EngineSettings.h"
#include "Core/Object/ObjectCore.h"
#include "imgui.h"

// Semantic editor colors read live from CEditorColorSettings, so use these instead of hardcoded ImVec4s.
namespace Lumina::EditorColors
{
    inline ImVec4 ToImVec4(const FVector4& C) { return ImVec4(C.x, C.y, C.z, C.w); }

    inline const CEditorColorSettings& Palette() { return *GetDefault<CEditorColorSettings>(); }

    inline ImVec4 Accent()        { return ToImVec4(Palette().Accent); }
    inline ImVec4 AccentAlt()     { return ToImVec4(Palette().AccentAlt); }
    inline ImVec4 Success()       { return ToImVec4(Palette().Success); }
    inline ImVec4 Warning()       { return ToImVec4(Palette().Warning); }
    inline ImVec4 Danger()        { return ToImVec4(Palette().Danger); }
    inline ImVec4 SectionHeader() { return ToImVec4(Palette().SectionHeader); }
    inline ImVec4 EntityIcon()    { return ToImVec4(Palette().EntityIcon); }
    inline ImVec4 TextPrimary()   { return ToImVec4(Palette().TextPrimary); }
    inline ImVec4 TextDim()       { return ToImVec4(Palette().TextDim); }
    inline ImVec4 TextMuted()     { return ToImVec4(Palette().TextMuted); }
    inline ImVec4 WindowBg()      { return ToImVec4(Palette().WindowBg); }
    inline ImVec4 FrameBg()       { return ToImVec4(Palette().FrameBg); }
    inline ImVec4 TitleBg()       { return ToImVec4(Palette().TitleBg); }
    inline ImVec4 Button()        { return ToImVec4(Palette().Button); }
    inline ImVec4 Header()        { return ToImVec4(Palette().Header); }
    inline ImVec4 Border()        { return ToImVec4(Palette().Border); }
    inline ImVec4 PanelBg()       { return ToImVec4(Palette().PanelBg); }
    inline ImVec4 RowBg()         { return ToImVec4(Palette().RowBg); }
    inline ImVec4 RowBgHovered()  { return ToImVec4(Palette().RowBgHovered); }
    inline ImVec4 RowBgActive()   { return ToImVec4(Palette().RowBgActive); }
    inline ImVec4 ComponentHeader() { return ToImVec4(Palette().ComponentHeader); }
    inline ImVec4 PropertyCategoryBorder() { return ToImVec4(Palette().PropertyCategoryBorder); }

    // Derivations.
    inline float  Clamp01(float V)                    { return V < 0.0f ? 0.0f : (V > 1.0f ? 1.0f : V); }
    inline ImVec4 WithAlpha(const ImVec4& C, float A) { return ImVec4(C.x, C.y, C.z, A); }
    inline ImVec4 Lighten(const ImVec4& C, float D)   { return ImVec4(Clamp01(C.x + D), Clamp01(C.y + D), Clamp01(C.z + D), C.w); }
    inline ImU32  U32(const ImVec4& C)                { return ImGui::ColorConvertFloat4ToU32(C); }

    inline ImU32 U32(const FVector4& C, float Alpha = 1.0f, float Shade = 1.0f)
    {
        return U32(ImVec4(C.x * Shade, C.y * Shade, C.z * Shade, C.w * Alpha));
    }

    inline ImU32 ScaleAlpha(ImU32 Color, float Scale)
    {
        const float  Alpha   = (float)((Color >> IM_COL32_A_SHIFT) & 0xFF) * Scale;
        const uint32 Clamped = (uint32)(Alpha < 0.0f ? 0.0f : (Alpha > 255.0f ? 255.0f : Alpha));
        return (Color & ~IM_COL32_A_MASK) | (Clamped << IM_COL32_A_SHIFT);
    }
}
