#pragma once

#include "imgui.h"
#include "Containers/String.h"
#include "Core/LuminaMacros.h"

// Number fields whose typed text may be a sum, such as 90/4 or (1.5+2)*3.
namespace Lumina::ImGuiX
{
    // For a custom widget, which draws the typed value in its own place while IsTypingValue.
    RUNTIME_API void OpenTypedValue(ImGuiID Id, ImGuiDataType DataType, const void* Data);
    NODISCARD RUNTIME_API bool IsTypingValue(ImGuiID Id);
    RUNTIME_API bool DrawTypedValue(const char* Label, ImGuiDataType DataType, void* Data, const void* Min = nullptr,
        const void* Max = nullptr, const char* Format = nullptr);

    RUNTIME_API bool DragScalar(const char* Label, ImGuiDataType DataType, void* Data, float Speed = 1.0f,
        const void* Min = nullptr, const void* Max = nullptr, const char* Format = nullptr, ImGuiSliderFlags Flags = 0);
    // Format with only the decimals Data needs, so 12.000 m reads 12 m.
    NODISCARD RUNTIME_API FFixedString TrimmedFormat(const char* Format, ImGuiDataType DataType, const void* Data);
    // A DragScalar shown that way, with every decimal back while it is edited so its text holds still.
    RUNTIME_API bool DragScalarTrimmed(const char* Label, ImGuiDataType DataType, void* Data, float Speed, const void* Min, const void* Max, const char* Format);
    RUNTIME_API bool DragScalarN(const char* Label, ImGuiDataType DataType, void* Data, int Components, float Speed = 1.0f,
        const void* Min = nullptr, const void* Max = nullptr, const char* Format = nullptr, ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool InputScalar(const char* Label, ImGuiDataType DataType, void* Data, const void* Step = nullptr,
        const void* StepFast = nullptr, const char* Format = nullptr, ImGuiInputTextFlags Flags = 0);
    RUNTIME_API bool InputScalarN(const char* Label, ImGuiDataType DataType, void* Data, int Components, const void* Step = nullptr,
        const void* StepFast = nullptr, const char* Format = nullptr, ImGuiInputTextFlags Flags = 0);
    RUNTIME_API bool SliderScalar(const char* Label, ImGuiDataType DataType, void* Data, const void* Min, const void* Max,
        const char* Format = nullptr, ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool SliderScalarN(const char* Label, ImGuiDataType DataType, void* Data, int Components, const void* Min, const void* Max,
        const char* Format = nullptr, ImGuiSliderFlags Flags = 0);

    // The format is required, since the call without one is the styled slider in ImGuiX.h.
    RUNTIME_API bool SliderFloat(const char* Label, float* Data, float Min, float Max, const char* Format, ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool SliderInt(const char* Label, int* Data, int Min, int Max, const char* Format,
        ImGuiSliderFlags Flags = ImGuiSliderFlags_ClampOnInput);
    RUNTIME_API bool InputFloat(const char* Label, float* Data, float Step = 0.0f, float StepFast = 0.0f,
        const char* Format = "%.3f", ImGuiInputTextFlags Flags = 0);
    RUNTIME_API bool InputInt(const char* Label, int* Data, int Step = 1, int StepFast = 100, ImGuiInputTextFlags Flags = 0);
    RUNTIME_API bool DragFloat2(const char* Label, float Data[2], float Speed = 1.0f, float Min = 0.0f, float Max = 0.0f,
        const char* Format = "%.3f", ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool DragFloat(const char* Label, float* Data, float Speed = 1.0f, float Min = 0.0f, float Max = 0.0f,
        const char* Format = "%.3f", ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool DragInt(const char* Label, int* Data, float Speed = 1.0f, int Min = 0, int Max = 0,
        const char* Format = "%d", ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool DragFloat3(const char* Label, float Data[3], float Speed = 1.0f, float Min = 0.0f, float Max = 0.0f,
        const char* Format = "%.3f", ImGuiSliderFlags Flags = 0);
    RUNTIME_API bool DragFloat4(const char* Label, float Data[4], float Speed = 1.0f, float Min = 0.0f, float Max = 0.0f,
        const char* Format = "%.3f", ImGuiSliderFlags Flags = 0);
}
