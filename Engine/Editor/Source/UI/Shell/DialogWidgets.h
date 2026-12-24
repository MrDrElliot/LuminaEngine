#pragma once

#include <imgui.h>
#include "Tools/UI/ImGui/ImGuiX.h"

// What the editor's own dialogs share, so they line up and answer the same keys.
namespace Lumina::DialogWidgets
{
    void Title(const char* Text, const ImVec4& Color);
    void SectionHeader(const char* Label);
    void DimText(const char* Text);

    enum class EConfirm : uint8 { None, Confirm, Cancel };

    // Cancel and the action side by side along the bottom, each half the dialog wide.
    NODISCARD EConfirm ConfirmRow(const char* ActionLabel, ImGuiX::EButtonTone Tone);
    NODISCARD float ConfirmRowHeight();

    enum class ESaveChoice : uint8 { None, Save, Discard, Cancel };

    // Flush right on the current line. Enter saves and Escape cancels.
    NODISCARD ESaveChoice SaveChoiceRow(const char* SaveLabel, bool bCanSave = true);

    // Drops the cursor so a row this tall ends at the bottom of the dialog.
    void AlignToBottom(float RowHeight);
}
