#include "Containers/StringFormat.h"
#include "RuntimePCH.h"
#include <iterator>
#include "ImGuiX.h"
#include "ImGuiXNumeric.h"

#include "Core/Object/InstancedStruct.h"
#include "EditorColors.h"
#include "ImGuiDesignIcons.h"
#include "ImGuiRenderer.h"
#include "imgui_internal.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Application/Application.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Windows/Window.h"
#include "Paths/Paths.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RHITexture.h"
#include "Assets/AssetTypes/Textures/Texture.h"

namespace Lumina::ImGuiX
{
    namespace
    {
        float GUIScale = 1.0f;
    }

    float GetUIScale()
    {
        return GUIScale;
    }

    void SetUIScale(float Scale)
    {
        GUIScale = Scale > 0.0f ? Scale : 1.0f;
    }

    static void EndInnermostWindow(const ImGuiContext& Context)
    {
        if (Context.CurrentTable != nullptr && Context.CurrentTable->InnerWindow == Context.CurrentWindow)
        {
            ImGui::EndTable();
        }
        else if (Context.CurrentWindow->Flags & ImGuiWindowFlags_ChildWindow)
        {
            ImGui::EndChild();
        }
        else
        {
            ImGui::End();
        }
    }

    void DrawGuarded(TFunctionRef<void()> Draw)
    {
        ImGuiContext& Context = *ImGui::GetCurrentContext();
        const bool bAssertOnRecovery = Context.IO.ConfigErrorRecoveryEnableAssert;
        Context.IO.ConfigErrorRecoveryEnableAssert = false;

        ImGuiErrorRecoveryState Recovery;
        ImGui::ErrorRecoveryStoreState(&Recovery);
        const int HostTables = Context.TablesTempDataStacked;
        const int HostTabBars = Context.CurrentTabBarStack.Size;
        const int HostMultiSelects = Context.MultiSelectTempDataStacked;

        Draw();

        while (Context.CurrentWindowStack.Size > Recovery.SizeOfWindowStack)
        {
            EndInnermostWindow(Context);
        }
        while (Context.TablesTempDataStacked > HostTables && Context.CurrentTable != nullptr)
        {
            ImGui::EndTable();
        }
        while (Context.CurrentTabBarStack.Size > HostTabBars && Context.CurrentTabBar != nullptr)
        {
            ImGui::EndTabBar();
        }
        while (Context.MultiSelectTempDataStacked > HostMultiSelects && Context.CurrentMultiSelect != nullptr)
        {
            ImGui::EndMultiSelect();
        }

        // Hidden because the recovery would close what the caller itself still has open in this window.
        ImGuiTable* const HostTable = std::exchange(Context.CurrentTable, nullptr);
        ImGuiTabBar* const HostTabBar = std::exchange(Context.CurrentTabBar, nullptr);
        ImGuiMultiSelectTempData* const HostMultiSelect = std::exchange(Context.CurrentMultiSelect, nullptr);
        ImGui::ErrorRecoveryTryToRecoverState(&Recovery);
        Context.CurrentTable = HostTable;
        Context.CurrentTabBar = HostTabBar;
        Context.CurrentMultiSelect = HostMultiSelect;

        Context.IO.ConfigErrorRecoveryEnableAssert = bAssertOnRecovery;
    }

    namespace Detail
    {
        static void DisplayStateCallback(const ImDrawList*, const ImDrawCmd*)
        {
            // Intentionally empty, since the backend intercepts this by identity before it would run.
        }

        ImDrawCallback GetDisplayStateCallback()
        {
            return &DisplayStateCallback;
        }
    }

    void BeginHDRPreview(ImDrawList* DrawList, float ExposureStops)
    {
        if (DrawList == nullptr)
        {
            return;
        }

        Detail::FImGuiDisplayState State;
        State.DisplayMode = Detail::GDisplayModeHDR;
        State.Exposure    = std::exp2(ExposureStops);

        // A non-zero size makes ImGui copy the payload into the draw list, so it outlives this call.
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    void BeginSceneDisplay(ImDrawList* DrawList)
    {
        if (DrawList == nullptr)
        {
            return;
        }

        Detail::FImGuiDisplayState State;
        State.DisplayMode = Detail::GDisplayModeScene;
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    void EndSceneDisplay(ImDrawList* DrawList)
    {
        EndTextureDisplay(DrawList);
    }

    void EndHDRPreview(ImDrawList* DrawList)
    {
        if (DrawList == nullptr)
        {
            return;
        }

        Detail::FImGuiDisplayState State;
        State.DisplayMode = Detail::GDisplayModeDirect;
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    static bool IsHDRFormat(EFormat Format)
    {
        return Format == EFormat::RGBA16_FLOAT || Format == EFormat::RGBA32_FLOAT || Format == EFormat::R11G11B10_FLOAT;
    }

    void BeginTextureDisplay(ImDrawList* DrawList, const CTexture* Texture, float ExposureStops, bool bToneMapHDR)
    {
        if (DrawList == nullptr || Texture == nullptr || Texture->TextureResource == nullptr)
        {
            return;
        }

        const EFormat Format = Texture->TextureResource->ImageDescription.Format;
        if (IsHDRFormat(Format) && bToneMapHDR)
        {
            BeginHDRPreview(DrawList, ExposureStops);
            return;
        }

        Detail::FImGuiDisplayState State;
        if (Texture->ColorSpace == ETextureColorSpace::NormalMap)
        {
            State.DisplayMode = Detail::GDisplayModeNormalMap;
        }
        else
        {
            State.DisplayMode = Texture->SamplesLinearColor() || IsHDRFormat(Format) ? Detail::GDisplayModeLinear : Detail::GDisplayModeDirect;
        }
        State.Exposure    = std::exp2(ExposureStops);
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    void EndTextureDisplay(ImDrawList* DrawList)
    {
        if (DrawList == nullptr)
        {
            return;
        }

        Detail::FImGuiDisplayState State;
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    void TextureImage(const CTexture* Texture, const ImVec2& Size, const ImVec2& UV0, const ImVec2& UV1)
    {
        if (Texture == nullptr)
        {
            return;
        }

        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        BeginTextureDisplay(DrawList, Texture);
        ImGui::Image(ToImTextureRef((uint32)Texture->GetResourceID()), Size, UV0, UV1);
        EndTextureDisplay(DrawList);
    }

    void BeginArrayPreview(ImDrawList* DrawList, uint32 Slice, bool bEncodeLinear)
    {
        if (DrawList == nullptr)
        {
            return;
        }

        Detail::FImGuiDisplayState State;
        State.bIsArray    = 1;
        State.ArraySlice  = Slice;
        State.DisplayMode = bEncodeLinear ? Detail::GDisplayModeLinear : Detail::GDisplayModeDirect;

        // A non-zero size makes ImGui copy the payload into the draw list, so it outlives this call.
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    void EndArrayPreview(ImDrawList* DrawList)
    {
        if (DrawList == nullptr)
        {
            return;
        }

        // Every other ImGui draw depends on the default state, so this pair must not be left unbalanced.
        Detail::FImGuiDisplayState State;
        DrawList->AddCallback(Detail::GetDisplayStateCallback(), &State, sizeof(State));
    }

    void PushMenuWindowStyle()
    {
        using namespace EditorColors;
        const float Scale = GetUIScale();
        ImGui::PushStyleColor(ImGuiCol_PopupBg, WithAlpha(Lighten(WindowBg(), -0.02f), 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border,  Border());
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding,   8.0f * Scale);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,   ImVec2(6.0f * Scale, 6.0f * Scale));
    }

    void PopMenuWindowStyle()
    {
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    }

    void PushMenuItemStyle()
    {
        using namespace EditorColors;
        const float Scale = GetUIScale();
        ImGui::PushStyleColor(ImGuiCol_Text,          TextPrimary());
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, WithAlpha(Accent(), 0.28f));
        ImGui::PushStyleColor(ImGuiCol_Header,        WithAlpha(Accent(), 0.16f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,  WithAlpha(Accent(), 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Separator,     WithAlpha(Border(), 0.65f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,    4.0f * Scale);
        ImGui::PushStyleVar(ImGuiStyleVar_MenuItemRounding, 4.0f * Scale);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,      ImVec2(8.0f * Scale, 3.0f * Scale));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,     ImVec2(10.0f * Scale, 5.0f * Scale));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(8.0f * Scale, 4.0f * Scale));
    }

    void PopMenuItemStyle()
    {
        ImGui::PopStyleVar(5);
        ImGui::PopStyleColor(5);
    }

    void TextTooltip_Internal(FStringView String)
    {
        ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            if (ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None))
            {
                ImGui::TextUnformatted(String.GetData());
                ImGui::EndTooltip();
            }
        }
        ImGui::PopStyleVar();
    }

    void WrappedTooltip_Internal(FStringView String)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 6));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            if (ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_None))
            {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
                ImGui::TextUnformatted(String.GetData(), String.GetData() + String.Len());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        ImGui::PopStyleVar();
    }

    void HelpMarker(FStringView Help)
    {
        HelpMarkerIcon("(?)", Help);
    }

    void HelpMarkerIcon(const char* Icon, FStringView Help)
    {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextUnformatted(Icon);
        ImGui::PopStyleColor();
        WrappedTooltip_Internal(Help);
    }

    FString FitText(ImFont* Font, float FontSize, FStringView Text, float MaxWidth)
    {
        const auto WidthOf = [&](FStringView Part) { return Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, Part.begin(), Part.end()).x; };
        if (Text.IsEmpty() || WidthOf(Text) <= MaxWidth)
        {
            return FString(Text);
        }

        constexpr FStringView Ellipsis = "...";
        const float Budget = MaxWidth - WidthOf(Ellipsis);
        while (!Text.IsEmpty() && WidthOf(Text) > Budget)
        {
            char Removed;
            do
            {
                Removed = Text.Last();
                Text.RemoveSuffix(1);
            }
            while (!Text.IsEmpty() && (Removed & 0xC0) == 0x80);
        }

        FString Fitted(Text);
        Fitted += Ellipsis;
        return Fitted;
    }

    void TextColoredUnformatted(const ImVec4& Color, const FFixedString& String)
    {
    	ImGui::PushStyleColor(ImGuiCol_Text, Color);
    	ImGui::TextUnformatted(*String);
    	ImGui::PopStyleColor();
    }

    void TextUnformatted(FStringView String)
    {
    	ImGui::TextUnformatted(String.GetData(), String.GetData() + String.Len());
    }

    bool ToneButton(const char* Label, EButtonTone Tone, const ImVec2& Size)
    {
        if (Tone == EButtonTone::Neutral)
        {
            return ImGui::Button(Label, Size);
        }

        const ImVec4 Base = ImGui::GetStyle().Colors[ImGuiCol_Button];
        const ImVec4 Tint = Tone == EButtonTone::Primary ? EditorColors::Accent() : EditorColors::Danger();
        const float  Mix  = Tone == EButtonTone::Primary ? 0.55f : 0.30f;

        auto Blend = [&](float Amount)
        {
            return ImVec4(Base.x + (Tint.x - Base.x) * Amount, Base.y + (Tint.y - Base.y) * Amount, Base.z + (Tint.z - Base.z) * Amount, 1.0f);
        };

        ImGui::PushStyleColor(ImGuiCol_Button,        Blend(Mix));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Blend(Mix + 0.15f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  Blend(Mix - 0.10f));
        const bool bPressed = ImGui::Button(Label, Size);
        ImGui::PopStyleColor(3);
        return bPressed;
    }

    float ButtonWidth(const char* Label, float MinWidth)
    {
        const float Width = ImGui::CalcTextSize(Label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        return Width < MinWidth ? MinWidth : Width;
    }

    void AlignRight(float ContentWidth)
    {
        const float Slack = ImGui::GetContentRegionAvail().x - ContentWidth;
        if (Slack > 0.0f)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + Slack);
        }
    }

    bool SelectAllCheckbox(const char* Label, uint32 NumChecked, uint32 NumTotal, bool& bOutCheckAll)
    {
        bool bAllChecked = NumTotal > 0 && NumChecked == NumTotal;
        const bool bMixed = NumChecked > 0 && NumChecked < NumTotal;

        ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, bMixed);
        const bool bClicked = ImGui::Checkbox(Label, &bAllChecked);
        ImGui::PopItemFlag();

        bOutCheckAll = bAllChecked;
        return bClicked;
    }

    bool ToggleSwitch(const char* Label, bool* Value)
    {
        const ImGuiStyle& Style = ImGui::GetStyle();
        const float Height = ImGui::GetFrameHeight();
        const float TrackHeight = Height * 0.72f;
        const float TrackWidth = Height * 1.8f;
        const float KnobRadius = TrackHeight * 0.37f;
        const char* Status = *Value ? "On" : "Off";
        const char* LabelEnd = ImGui::FindRenderedTextEnd(Label);
        const float StatusWidth = ImMax(ImGui::CalcTextSize("On").x, ImGui::CalcTextSize("Off").x);
        const float LabelWidth = LabelEnd != Label ? Style.ItemInnerSpacing.x + ImGui::CalcTextSize(Label, LabelEnd).x : 0.0f;
        const float Width = TrackWidth + Style.ItemInnerSpacing.x + StatusWidth + LabelWidth;

        const ImVec2 Position = ImGui::GetCursorScreenPos();
        const bool Pressed = ImGui::InvisibleButton(Label, ImVec2(Width, Height));
        if (Pressed)
        {
            *Value = !*Value;
            ImGui::MarkItemEdited(ImGui::GetItemID());
            Status = *Value ? "On" : "Off";
        }

        const bool Hovered = ImGui::IsItemHovered();
        if (Hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        const float CenterY = Position.y + Height * 0.5f;
        const ImVec2 TrackMin(Position.x, CenterY - TrackHeight * 0.5f);
        const ImVec2 TrackMax(Position.x + TrackWidth, CenterY + TrackHeight * 0.5f);
        const float KnobX = *Value ? TrackMax.x - TrackHeight * 0.5f : TrackMin.x + TrackHeight * 0.5f;
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        const ImGuiCol TrackColor = *Value
            ? (Hovered ? ImGuiCol_SliderGrabActive : ImGuiCol_SliderGrab)
            : (Hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
        DrawList->AddRectFilled(TrackMin, TrackMax, ImGui::GetColorU32(TrackColor), TrackHeight * 0.5f);
        DrawList->AddRect(TrackMin, TrackMax, ImGui::GetColorU32(ImGuiCol_Border), TrackHeight * 0.5f);
        DrawList->AddCircleFilled(ImVec2(KnobX, CenterY), KnobRadius, ImGui::GetColorU32(ImGuiCol_Text));

        const ImVec2 StatusPosition(TrackMax.x + Style.ItemInnerSpacing.x,
            CenterY - ImGui::GetFontSize() * 0.5f);
        DrawList->AddText(StatusPosition, ImGui::GetColorU32(*Value ? ImGuiCol_Text : ImGuiCol_TextDisabled), Status);
        if (LabelWidth > 0.0f)
        {
            DrawList->AddText(ImVec2(StatusPosition.x + StatusWidth + Style.ItemInnerSpacing.x, StatusPosition.y),
                ImGui::GetColorU32(ImGuiCol_Text), Label, LabelEnd);
        }
        ImGui::RenderNavCursor(ImRect(Position, ImVec2(Position.x + Width, Position.y + Height)), ImGui::GetItemID());
        return Pressed;
    }

    bool SegmentedControl(const char* Label, int32* Index, const char* const Items[], int32 Count, float Width)
    {
        if (Count <= 0 || ImGui::GetCurrentWindow()->SkipItems)
        {
            return false;
        }

        const ImGuiStyle& Style = ImGui::GetStyle();
        const float Height = ImGui::GetFrameHeight();
        const char* LabelEnd = ImGui::FindRenderedTextEnd(Label);
        const float LabelWidth = LabelEnd != Label ? Style.ItemInnerSpacing.x + ImGui::CalcTextSize(Label, LabelEnd).x : 0.0f;

        // A segment never shrinks below a square, so the control stays clickable in a narrow column.
        const float TrackWidth = ImMax(Width > 0.0f ? Width : ImGui::CalcItemWidth(), Height * float(Count));
        const float SegmentWidth = TrackWidth / float(Count);

        const ImVec2 Position = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton(Label, ImVec2(TrackWidth + LabelWidth, Height));
        const ImGuiID Id = ImGui::GetItemID();

        const bool bValid = *Index >= 0 && *Index < Count;
        const int32 Current = bValid ? *Index : Constants::kIndexNone;
        const float MouseX = ImGui::GetIO().MousePos.x;
        auto SegmentUnderMouse = [&]()
        {
            return ImClamp(int32((MouseX - Position.x) / SegmentWidth), 0, Count - 1);
        };

        const bool bHovered = ImGui::IsItemHovered();
        const bool bOverTrack = bHovered && MouseX < Position.x + TrackWidth;
        const int32 HoveredSegment = bOverTrack ? SegmentUnderMouse() : Constants::kIndexNone;

        int32 Picked = Current;

        // Held, the pick follows the pointer, so a press picks and a drag slides; past either end it clamps.
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            Picked = SegmentUnderMouse();
        }

        // Owning the arrows while focused keeps keyboard navigation from moving focus off the control instead.
        if (ImGui::IsItemFocused())
        {
            ImGui::SetKeyOwner(ImGuiKey_LeftArrow, Id);
            ImGui::SetKeyOwner(ImGuiKey_RightArrow, Id);
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, ImGuiInputFlags_Repeat, Id))
            {
                Picked = Current == Constants::kIndexNone ? 0 : ImMax(Current - 1, 0);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, ImGuiInputFlags_Repeat, Id))
            {
                Picked = Current == Constants::kIndexNone ? 0 : ImMin(Current + 1, Count - 1);
            }
        }

        const bool bChanged = Picked != Constants::kIndexNone && Picked != Current;
        if (bChanged)
        {
            *Index = Picked;
            ImGui::MarkItemEdited(Id);
        }

        // Eased toward the pick at the same speed at any frame rate; a fresh or unset control starts on it.
        float* Slide = ImGui::GetStateStorage()->GetFloatRef(Id, -1.0f);
        if (Picked == Constants::kIndexNone)
        {
            *Slide = -1.0f;
        }
        else if (*Slide < 0.0f)
        {
            *Slide = float(Picked);
        }
        else
        {
            *Slide = ImLerp(*Slide, float(Picked), 1.0f - std::exp(-20.0f * ImGui::GetIO().DeltaTime));
            if (ImFabs(*Slide - float(Picked)) < 0.001f)
            {
                *Slide = float(Picked);
            }
        }

        if (bOverTrack)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }

        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        const ImVec2 TrackMin = Position;
        const ImVec2 TrackMax(Position.x + TrackWidth, Position.y + Height);
        const float Inset = ImMax(2.0f, Height * 0.1f);
        const float TrackRounding = Height * 0.5f;
        const float PillRounding = (Height - Inset * 2.0f) * 0.5f;

        DrawList->AddRectFilled(TrackMin, TrackMax, ImGui::GetColorU32(bHovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), TrackRounding);

        if (HoveredSegment != Constants::kIndexNone && HoveredSegment != Picked && !ImGui::IsItemActive())
        {
            const float X0 = TrackMin.x + SegmentWidth * float(HoveredSegment);
            DrawList->AddRectFilled(ImVec2(X0 + Inset, TrackMin.y + Inset), ImVec2(X0 + SegmentWidth - Inset, TrackMax.y - Inset),
                ImGui::GetColorU32(ImGuiCol_FrameBgActive), PillRounding);
        }

        // Dividers only between two unpicked segments, since the pill already separates its neighbors.
        for (int32 Boundary = 1; Boundary < Count; ++Boundary)
        {
            if (Picked != Constants::kIndexNone && (Boundary == Picked || Boundary == Picked + 1))
            {
                continue;
            }
            const float X = ImFloor(TrackMin.x + SegmentWidth * float(Boundary));
            DrawList->AddLine(ImVec2(X, TrackMin.y + Height * 0.25f), ImVec2(X, TrackMax.y - Height * 0.25f), ImGui::GetColorU32(ImGuiCol_Border));
        }

        if (*Slide >= 0.0f)
        {
            const float X0 = TrackMin.x + SegmentWidth * *Slide;
            const ImGuiCol PillColor = ImGui::IsItemActive() || bHovered ? ImGuiCol_SliderGrabActive : ImGuiCol_SliderGrab;
            DrawList->AddRectFilled(ImVec2(X0 + Inset, TrackMin.y + Inset), ImVec2(X0 + SegmentWidth - Inset, TrackMax.y - Inset),
                ImGui::GetColorU32(PillColor), PillRounding);
        }

        DrawList->AddRect(TrackMin, TrackMax, ImGui::GetColorU32(ImGuiCol_Border), TrackRounding);

        for (int32 Segment = 0; Segment < Count; ++Segment)
        {
            const ImVec2 SegmentMin(TrackMin.x + SegmentWidth * float(Segment) + Inset * 2.0f, TrackMin.y);
            const ImVec2 SegmentMax(TrackMin.x + SegmentWidth * float(Segment + 1) - Inset * 2.0f, TrackMax.y);
            const ImRect Clip(SegmentMin, SegmentMax);

            const bool bEmphasized = Segment == Picked || Segment == HoveredSegment;
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(bEmphasized ? ImGuiCol_Text : ImGuiCol_TextDisabled));
            ImGui::RenderTextClipped(SegmentMin, SegmentMax, Items[Segment], nullptr, nullptr, ImVec2(0.5f, 0.5f), &Clip);
            ImGui::PopStyleColor();

            // A clipped name is still readable on hover.
            if (Segment == HoveredSegment && ImGui::CalcTextSize(Items[Segment]).x > SegmentMax.x - SegmentMin.x)
            {
                ImGui::SetTooltip("%s", Items[Segment]);
            }
        }

        if (LabelWidth > 0.0f)
        {
            DrawList->AddText(ImVec2(TrackMax.x + Style.ItemInnerSpacing.x, Position.y + (Height - ImGui::GetFontSize()) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), Label, LabelEnd);
        }

        ImGui::RenderNavCursor(ImRect(TrackMin, TrackMax), Id);
        return bChanged;
    }

    ImVec2 CenteredIconPos(const char* Icon, const ImVec2& Min, const ImVec2& Max)
    {
        const ImVec2 Size = ImGui::CalcTextSize(Icon);
        ImVec2 Pos((Min.x + Max.x - Size.x) * 0.5f, (Min.y + Max.y - Size.y) * 0.5f);

        unsigned int Codepoint = 0;
        const char* IconEnd = Icon + strlen(Icon);
        const int GlyphBytes = ImTextCharFromUtf8(&Codepoint, Icon, IconEnd);
        ImFontBaked* Baked = ImGui::GetFontBaked();
        const ImFontGlyph* Glyph = (GlyphBytes > 0 && Icon + GlyphBytes == IconEnd) ? Baked->FindGlyphNoFallback((ImWchar)Codepoint) : nullptr;
        if (Glyph != nullptr && Glyph->Visible)
        {
            Pos.y = (Min.y + Max.y) * 0.5f - (Glyph->Y0 + Glyph->Y1) * 0.5f * (ImGui::GetFontSize() / Baked->Size) + 0.5f;
        }
        return Pos;
    }

    bool ButtonEx(char const* pIcon, char const* pLabel, ImVec2 const& size, const ImColor& backgroundColor, const ImColor& iconColor, const ImColor& foregroundColor, bool shouldCenterContents)
    {
    	// Taken from Esoterica.
    	
    	bool wasPressed = false;

        ImU32 HoveredColor = ImGui::ColorConvertFloat4ToU32(backgroundColor.Value * 1.15f);
        ImU32 ActiveColor  = ImGui::ColorConvertFloat4ToU32(backgroundColor.Value * 1.25f);

        if ( pIcon == nullptr || strlen( pIcon ) == 0 )
        {
            ImGui::PushStyleColor( ImGuiCol_Button, (ImVec4) backgroundColor );
            ImGui::PushStyleColor( ImGuiCol_ButtonHovered, HoveredColor );
            ImGui::PushStyleColor( ImGuiCol_ButtonActive, ActiveColor );
            ImGui::PushStyleColor( ImGuiCol_Text, (ImVec4) foregroundColor );
            ImGui::PushStyleVar( ImGuiStyleVar_ButtonTextAlign, shouldCenterContents ? ImVec2( 0.5f, 0.5f ) : ImVec2( 0.0f, 0.5f ) );
            wasPressed = ImGui::Button( pLabel, size );
            ImGui::PopStyleColor( 4 );
            ImGui::PopStyleVar();
        }
        else // Icon button
        {
            ImGuiWindow* pWindow = ImGui::GetCurrentWindow();
            if ( pWindow->SkipItems )
            {
                return false;
            }

            char const* pID = nullptr;
            if ( pLabel == nullptr || strlen( pLabel ) == 0 )
            {
                pID = pIcon;
            }
            else
            {
                pID = pLabel;
            }

            ImGuiID const ID = pWindow->GetID( pID );

            ImGuiStyle const& style = ImGui::GetStyle();
            ImVec2 const iconSize = ImGui::CalcTextSize( pIcon, nullptr, true );
            ImVec2 const labelSize = ImGui::CalcTextSize( pLabel, nullptr, true );
            float const spacing = ( iconSize.x > 0 && labelSize.x > 0 ) ? style.ItemSpacing.x : 0.0f;
            float const buttonWidth = labelSize.x + iconSize.x + spacing;
            float const buttonWidthWithFramePadding = buttonWidth + ( style.FramePadding.x * 2.0f );
            float const textHeightMax = Math::Max( iconSize.y, labelSize.y );
            float const buttonHeight = Math::Max( ImGui::GetFrameHeight(), textHeightMax );

            ImVec2 const pos = pWindow->DC.CursorPos;
            ImVec2 const finalButtonSize = ImGui::CalcItemSize( size, buttonWidthWithFramePadding, buttonHeight );

            ImGui::ItemSize( finalButtonSize, 0 );
            ImRect const bb( pos, pos + finalButtonSize );
            if ( !ImGui::ItemAdd( bb, ID ) )
            {
                return false;
            }

            bool hovered, held;
            wasPressed = ImGui::ButtonBehavior( bb, ID, &hovered, &held, 0 );

            ImGui::PushStyleColor( ImGuiCol_Button, (ImVec4) backgroundColor );
            ImGui::PushStyleColor( ImGuiCol_ButtonHovered, HoveredColor );
            ImGui::PushStyleColor( ImGuiCol_ButtonActive, ActiveColor );
            ImGui::PushStyleColor( ImGuiCol_Text, (ImVec4) foregroundColor );

            ImU32 const color = ImGui::GetColorU32( ( held && hovered ) ? ImGuiCol_ButtonActive : hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button );
            //ImGui::RenderNavCursor( bb, ID );
            ImGui::RenderFrame( bb.Min, bb.Max, color, true, style.FrameRounding );

            const ImU32 finalIconColor = iconColor;

            // Left-aligning a lone glyph looks ragged across icons with different advance widths.
            if ( shouldCenterContents || labelSize.x <= 0.0f )
            {
                if ( labelSize.x > 0 )
                {
                    ImVec2 const textOffset( ( bb.GetWidth() / 2 ) - ( buttonWidthWithFramePadding / 2 ) + iconSize.x + spacing + style.FramePadding.x, 0 );
                    ImGui::RenderTextClipped( bb.Min + textOffset, bb.Max, pLabel, NULL, &labelSize, ImVec2( 0, 0.5f ), &bb );

                    float const offsetX = textOffset.x - iconSize.x - spacing;
                    float const offsetY = ( ( bb.GetHeight() - textHeightMax ) / 2.0f );
                    ImVec2 const iconOffset( offsetX, offsetY );
                    pWindow->DrawList->AddText( pos + iconOffset, finalIconColor, pIcon );
                }
                else
                {
                    pWindow->DrawList->AddText( CenteredIconPos( pIcon, bb.Min, bb.Max ), finalIconColor, pIcon );
                }
            }
            else
            {
                ImVec2 const textOffset( iconSize.x + spacing + style.FramePadding.x, 0 );
                ImGui::RenderTextClipped( bb.Min + textOffset, bb.Max, pLabel, NULL, &labelSize, ImVec2( 0, 0.5f ), &bb );

                float const iconHeightOffset = ( ( bb.GetHeight() - iconSize.y ) / 2.0f );
                pWindow->DrawList->AddText( pos + ImVec2( style.FramePadding.x, iconHeightOffset ), finalIconColor, pIcon );
            }

            ImGui::PopStyleColor( 4 );
        }

        return wasPressed;
    }

    namespace
    {
        ImU32 LerpColor(ImU32 A, ImU32 B, float T)
        {
            return ImGui::ColorConvertFloat4ToU32(ImLerp(ImGui::ColorConvertU32ToFloat4(A), ImGui::ColorConvertU32ToFloat4(B), ImSaturate(T)));
        }

        // Shared float/int implementation. Capsule track + shaded circular ("sphere") knob.
        bool SliderScalarStyled(const char* Label, ImGuiDataType DataType, void* Value, const void* Min, const void* Max, ESliderFlags Flags, const char* Format, const FSliderStyle* StyleOverride)
        {
            ImGuiWindow* Window = ImGui::GetCurrentWindow();
            if (Window->SkipItems)
            {
                return false;
            }

            ImGuiContext& g = *GImGui;
            const ImGuiStyle& Style = g.Style;
            const ImGuiID ID = Window->GetID(Label);
            const float Scale = GetUIScale();

            const FSliderStyle SS = StyleOverride ? *StyleOverride : FSliderStyle();
            const float KnobRadius = ImMax(2.0f, SS.KnobRadius * Scale);
            const float TrackHeight = ImMax(2.0f, SS.TrackHeight * Scale);
            const bool ReadOnly = EnumHasAnyFlags(Flags, ESliderFlags::ReadOnly);

            if (!ReadOnly && IsTypingValue(ID))
            {
                return DrawTypedValue(Label, DataType, Value, nullptr, nullptr, Format);
            }

            const float Width = ImGui::CalcItemWidth();
            const ImVec2 LabelSize = ImGui::CalcTextSize(Label, nullptr, true);
            const float RowHeight = ImMax(KnobRadius * 2.0f, g.FontSize + Style.FramePadding.y * 2.0f);

            const ImVec2 Pos = Window->DC.CursorPos;
            const ImRect FrameBB(Pos, Pos + ImVec2(Width, RowHeight));
            const ImRect TotalBB(FrameBB.Min, FrameBB.Max + ImVec2(LabelSize.x > 0.0f ? Style.ItemInnerSpacing.x + LabelSize.x : 0.0f, 0.0f));

            ImGui::ItemSize(TotalBB, Style.FramePadding.y);
            if (!ImGui::ItemAdd(TotalBB, ID, &FrameBB, ReadOnly ? 0 : ImGuiItemFlags_Inputable))
            {
                return false;
            }

            if (Format == nullptr)
            {
                Format = ImGui::DataTypeGetInfo(DataType)->PrintFmt;
            }

            const bool Hovered = ImGui::ItemHoverable(FrameBB, ID, g.LastItemData.ItemFlags);

            // Activation by click or nav, with Ctrl and click opening the text-input box.
            if (!ReadOnly)
            {
                const bool Clicked = Hovered && ImGui::IsMouseClicked(0, ImGuiInputFlags_None, ID);
                const bool MakeActive = (Clicked || g.NavActivateId == ID);
                if (MakeActive && Clicked)
                {
                    ImGui::SetKeyOwner(ImGuiKey_MouseLeft, ID);
                }
                if (MakeActive && ((Clicked && g.IO.KeyCtrl) || (g.NavActivateId == ID && (g.NavActivateFlags & ImGuiActivateFlags_PreferInput))))
                {
                    OpenTypedValue(ID, DataType, Value);
                }
                else if (MakeActive)
                {
                    memcpy(&g.ActiveIdValueOnActivation, Value, ImGui::DataTypeGetInfo(DataType)->Size);
                    ImGui::SetActiveID(ID, Window);
                    ImGui::SetFocusID(ID, Window);
                    ImGui::FocusWindow(Window);
                    g.ActiveIdUsingNavDirMask |= (1 << ImGuiDir_Left) | (1 << ImGuiDir_Right);
                }
            }

            // Forces the usable grab range to match the knob travel, so the cursor tracks the knob exactly.
            bool ValueChanged = false;
            if (!ReadOnly)
            {
                const float SavedGrabMinSize = g.Style.GrabMinSize;
                g.Style.GrabMinSize = ImMax(1.0f, 2.0f * (KnobRadius - 2.0f));
                ImRect GrabBB;
                const ImGuiSliderFlags Behavior = EnumHasAnyFlags(Flags, ESliderFlags::Logarithmic) ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None;
                ValueChanged = ImGui::SliderBehavior(FrameBB, ID, DataType, Value, Min, Max, Format, Behavior, &GrabBB);
                g.Style.GrabMinSize = SavedGrabMinSize;
                if (ValueChanged)
                {
                    ImGui::MarkItemEdited(ID);
                }
            }

            const bool Held = (g.ActiveId == ID);

            // Normalized position for the knob and fill.
            double DMin = 0.0, DMax = 0.0, DVal = 0.0;
            if (DataType == ImGuiDataType_Float)
            {
                DMin = *(const float*)Min; DMax = *(const float*)Max; DVal = *(const float*)Value;
            }
            else
            {
                DMin = (double)*(const int32*)Min; DMax = (double)*(const int32*)Max; DVal = (double)*(const int32*)Value;
            }
            // A positive range maps by its log as SliderBehavior does, while one touching zero falls back to linear.
            const bool bLogKnob = EnumHasAnyFlags(Flags, ESliderFlags::Logarithmic) && DMin > 0.0 && DMax > DMin;
            const float T = bLogKnob
                ? ImSaturate((float)(ImLog(ImMax(DVal, DMin) / DMin) / ImLog(DMax / DMin)))
                : ((DMax != DMin) ? ImSaturate((float)((DVal - DMin) / (DMax - DMin))) : 0.0f);

            const float TrackLeft = FrameBB.Min.x + KnobRadius;
            const float TrackRight = FrameBB.Max.x - KnobRadius;
            const float CenterY = ImFloor((FrameBB.Min.y + FrameBB.Max.y) * 0.5f + 0.5f);
            const float KnobX = TrackLeft + T * (TrackRight - TrackLeft);
            const ImVec2 KnobCenter(KnobX, CenterY);

            ImDrawList* DL = Window->DrawList;
            const float Rounding = TrackHeight * 0.5f;
            const ImVec2 TrackMin(FrameBB.Min.x, CenterY - TrackHeight * 0.5f);
            const ImVec2 TrackMax(FrameBB.Max.x, CenterY + TrackHeight * 0.5f);

            const ImU32 TrackCol = SS.TrackColor ? SS.TrackColor : ImGui::GetColorU32(ImGuiCol_FrameBg);
            const ImU32 FillCol = SS.FillColor ? SS.FillColor : ImGui::GetColorU32(ImGuiCol_SliderGrab);
            const ImU32 FillEndCol = SS.FillColorEnd ? SS.FillColorEnd : ImGui::GetColorU32(ImGuiCol_SliderGrabActive);
            const ImU32 KnobBase = SS.KnobColor ? SS.KnobColor : ImGui::ColorConvertFloat4ToU32(ImVec4(0.93f, 0.94f, 0.96f, 1.0f));
            const ImU32 KnobHovered = SS.KnobColorHovered ? SS.KnobColorHovered : IM_COL32(255, 255, 255, 255);
            const ImU32 KnobCol = (Held || Hovered) ? KnobHovered : KnobBase;

            // Track background.
            DL->AddRectFilled(TrackMin, TrackMax, TrackCol, Rounding);

            // Filled portion up to the knob center.
            const float FillRight = ImClamp(KnobX, TrackMin.x + Rounding, TrackMax.x);
            if (FillRight > TrackMin.x)
            {
                DL->AddRectFilled(TrackMin, ImVec2(FillRight, TrackMax.y), FillCol, Rounding, ImDrawFlags_RoundCornersLeft);
                if (EnumHasAnyFlags(Flags, ESliderFlags::FillGradient))
                {
                    // Overlay a left->knob gradient; color at the knob reflects its position along the full range.
                    const ImU32 EndCol = LerpColor(FillCol, FillEndCol, T);
                    DL->AddRectFilledMultiColor(ImVec2(TrackMin.x + Rounding, TrackMin.y), ImVec2(FillRight, TrackMax.y), FillCol, EndCol, EndCol, FillCol);
                }
            }

            // Glow halo behind the knob.
            if (EnumHasAnyFlags(Flags, ESliderFlags::Glow) && (Held || Hovered))
            {
                const ImU32 GlowInner = ImGui::ColorConvertFloat4ToU32(ImGui::ColorConvertU32ToFloat4(FillEndCol) * ImVec4(1, 1, 1, 0.30f));
                const ImU32 GlowOuter = ImGui::ColorConvertFloat4ToU32(ImGui::ColorConvertU32ToFloat4(FillEndCol) * ImVec4(1, 1, 1, 0.0f));
                DL->AddCircleFilled(KnobCenter, KnobRadius * 2.1f, GlowOuter);
                DL->AddCircleFilled(KnobCenter, KnobRadius * 1.6f, GlowInner);
            }

            // A drop shadow, body, colored rim and top highlight, so the knob reads as a sphere.
            DL->AddCircleFilled(KnobCenter + ImVec2(0.0f, KnobRadius * 0.18f), KnobRadius, IM_COL32(0, 0, 0, 55));
            DL->AddCircleFilled(KnobCenter, KnobRadius, KnobCol);
            DL->AddCircleFilled(KnobCenter + ImVec2(0.0f, KnobRadius * 0.22f), KnobRadius * 0.85f, IM_COL32(0, 0, 0, 22));
            DL->AddCircleFilled(KnobCenter - ImVec2(KnobRadius * 0.28f, KnobRadius * 0.30f), KnobRadius * 0.55f, IM_COL32(255, 255, 255, 60));
            DL->AddCircle(KnobCenter, KnobRadius, LerpColor(FillCol, IM_COL32(0, 0, 0, 255), 0.15f), 0, ImMax(1.0f, 1.5f * Scale));

            // Optional value readout, right-aligned over the track.
            if (EnumHasAnyFlags(Flags, ESliderFlags::AlwaysValue))
            {
                char Buf[64];
                const char* BufEnd = Buf + ImGui::DataTypeFormatString(Buf, IM_ARRAYSIZE(Buf), DataType, Value, Format);
                const ImVec2 TextSize = ImGui::CalcTextSize(Buf, BufEnd);
                const ImVec2 TextPos(FrameBB.Max.x - TextSize.x, CenterY - TextSize.y * 0.5f);
                DL->AddText(TextPos + ImVec2(1, 1), IM_COL32(0, 0, 0, 110), Buf, BufEnd);
                DL->AddText(TextPos, ImGui::GetColorU32(ImGuiCol_Text), Buf, BufEnd);
            }

            // Trailing label.
            if (LabelSize.x > 0.0f)
            {
                ImGui::RenderText(ImVec2(FrameBB.Max.x + Style.ItemInnerSpacing.x, FrameBB.Min.y + Style.FramePadding.y), Label);
            }

            if (EnumHasAnyFlags(Flags, ESliderFlags::ValueOnHover) && (Held || Hovered))
            {
                char Buf[64];
                ImGui::DataTypeFormatString(Buf, IM_ARRAYSIZE(Buf), DataType, Value, Format);
                ImGuiX::TextTooltip("{}", Buf);
            }

            return ValueChanged;
        }
    }

    bool SliderFloat(const char* Label, float* Value, float Min, float Max, ESliderFlags Flags, const char* Format, const FSliderStyle* Style)
    {
        return SliderScalarStyled(Label, ImGuiDataType_Float, Value, &Min, &Max, Flags, Format, Style);
    }

    bool SliderInt(const char* Label, int32* Value, int32 Min, int32 Max, ESliderFlags Flags, const char* Format, const FSliderStyle* Style)
    {
        return SliderScalarStyled(Label, ImGuiDataType_S32, Value, &Min, &Max, Flags, Format, Style);
    }

    bool SearchBar(const char* StrId, ImGuiTextFilter& Filter, const char* Hint, float Width)
    {
        const ImGuiStyle& Style = ImGui::GetStyle();
        const float ButtonWidth = ImGui::GetFrameHeight();

        // GetContentRegionAvail does not yet account for a scrollbar appearing on this same frame.
        const float Margin = Width > 0.0f ? 0.0f : Style.FramePadding.x;
        const float Avail  = Width > 0.0f ? Width : ImGui::GetContentRegionAvail().x;

        ImGui::SetNextItemWidth(Math::Max(Avail - ButtonWidth - Style.ItemSpacing.x - Margin, 48.0f));
        bool bChanged = Filter.Draw(StrId);

        if (Hint != nullptr && !Filter.IsActive())
        {
            const ImVec2 Min = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(ImVec2(Min.x + Style.FramePadding.x, Min.y + Style.FramePadding.y),
                ImGui::GetColorU32(ImGuiCol_TextDisabled), Hint);
        }

        ImGui::SameLine();

        ImGui::PushID(StrId);
        ImGui::BeginDisabled(!Filter.IsActive());
        if (ImGui::Button(LE_ICON_CLOSE, ImVec2(ButtonWidth, 0.0f)))
        {
            Filter.Clear();
            bChanged = true;
        }
        ImGui::EndDisabled();
        ImGui::PopID();

        return bChanged;
    }

    bool PassSearchFilter(FStringView Query, FStringView Text)
    {
        const char* Word      = Query.GetData();
        const char* QueryEnd  = Query.GetData() + Query.Len();
        const char* TextBegin = Text.GetData();
        const char* TextEnd   = Text.GetData() + Text.Len();

        while (Word < QueryEnd)
        {
            while (Word < QueryEnd && *Word == ' ')
            {
                ++Word;
            }

            const char* WordEnd = Word;
            while (WordEnd < QueryEnd && *WordEnd != ' ')
            {
                ++WordEnd;
            }

            if (WordEnd == Word)
            {
                break;
            }

            if (TextBegin == TextEnd || ImStristr(TextBegin, TextEnd, Word, WordEnd) == nullptr)
            {
                return false;
            }

            Word = WordEnd;
        }

        // An empty box, or one holding only spaces, filters nothing out.
        return true;
    }

    bool PassSearchFilter(const ImGuiTextFilter& Filter, FStringView Text)
    {
        return PassSearchFilter(FStringView(Filter.InputBuf), Text);
    }

    bool IsSearchableComboOpen(const char* StrId)
    {
        return ImGui::IsPopupOpen(ImHashStr("##ComboPopup", 0, ImGui::GetID(StrId)), ImGuiPopupFlags_None);
    }

    namespace
    {
        using FComboLabelFn = TFunction<FFixedString(int32)>;

        // Measured only while open, and ImGui honors a size constraint rather than forcing the button width.
        void FitOpenCombo(const char* StrId, int32 ItemCount, const FComboLabelFn& GetItemLabel, float IconWidth)
        {
            if (!IsSearchableComboOpen(StrId))
            {
                return;
            }

            float ContentWidth = 0.0f;
            for (int32 i = 0; i < ItemCount; ++i)
            {
                ContentWidth = ImMax(ContentWidth, ImGui::CalcTextSize(*GetItemLabel(i)).x);
            }

            const ImGuiStyle& Style = ImGui::GetStyle();
            const float Decorations = Style.FramePadding.x * 2.0f + Style.WindowPadding.x * 2.0f + Style.ScrollbarSize;
            const float MaxWidth    = ImGui::GetMainViewport()->WorkSize.x * 0.6f;
            const float FitWidth    = ImClamp(ContentWidth + IconWidth + Decorations, ImGui::CalcItemWidth(), MaxWidth);
            ImGui::SetNextWindowSizeConstraints(ImVec2(FitWidth, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        }

        // The search box of an open combo and the rows that pass it. Enter in the box takes the first one, which DrawItem is told.
        void DrawSearchedRows(int32 ItemCount, float RowHeight, const FComboLabelFn& GetItemLabel,
            const TFunction<void(int32 Index, const FFixedString& Label, bool bTaken)>& DrawItem, FFixedString* OutCreatedText = nullptr)
        {
            // Cleared as each list opens, so one serves them all.
            static ImGuiTextFilter Filter;

            const ImGuiStyle& Style = ImGui::GetStyle();
            const float PopupWidth = ImGui::GetContentRegionAvail().x;
            if (ImGui::IsWindowAppearing())
            {
                Filter.Clear();
                ImGui::SetKeyboardFocusHere();
            }
            Filter.Draw("##filter", PopupWidth);
            const bool bEnter = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
            bool bTakeNext = bEnter && Filter.IsActive() && OutCreatedText == nullptr;

            // Gray magnify hint while the search box is empty.
            if (!Filter.IsActive())
            {
                ImVec2 HintPos = ImGui::GetItemRectMin();
                HintPos.x += Style.FramePadding.x + 2.0f;
                HintPos.y += Style.FramePadding.y;
                ImGui::GetWindowDrawList()->AddText(HintPos, ImGui::GetColorU32(ImGuiCol_TextDisabled), LE_ICON_MAGNIFY " Search...");
            }

            ImGui::Separator();

            // Pushed first so the height math measures the rows actually drawn rather than default spacing.
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Style.ItemSpacing.x, 2.0f));

            // Reserves at least one row, so the empty-list message is never clipped.
            const int32 VisibleRows = ImClamp(ItemCount, 1, 12);
            const float ListHeight = VisibleRows * (RowHeight + Style.ItemSpacing.y) + Style.FramePadding.y * 2.0f;
            if (ImGui::BeginChild("##list", ImVec2(PopupWidth, ListHeight)))
            {
                bool bAnyVisible = false;

                if (OutCreatedText != nullptr && Filter.InputBuf[0] != 0)
                {
                    bool bExists = false;
                    for (int32 i = 0; i < ItemCount && !bExists; ++i)
                    {
                        bExists = strcmp(*GetItemLabel(i), Filter.InputBuf) == 0;
                    }

                    if (!bExists)
                    {
                        FFixedString Row = LE_ICON_PLUS "  Create \"";
                        Row += Filter.InputBuf;
                        Row += "\"";

                        if (ImGui::Selectable(*Row))
                        {
                            *OutCreatedText = Filter.InputBuf;
                            Filter.Clear();
                            ImGui::CloseCurrentPopup();
                        }
                        bAnyVisible = true;
                    }
                }

                for (int32 i = 0; i < ItemCount; ++i)
                {
                    const FFixedString Label = GetItemLabel(i);
                    if (!PassSearchFilter(Filter, *Label))
                    {
                        continue;
                    }
                    bAnyVisible = true;

                    ImGui::PushID(i);
                    DrawItem(i, Label, bTakeNext);
                    ImGui::PopID();
                    bTakeNext = false;
                }

                if (!bAnyVisible)
                {
                    ImGui::TextDisabled("No matches");
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
        }
    }

    int32 SearchableCombo(const char* StrId, const char* Preview, int32 ItemCount, int32 CurrentIndex, const TFunction<FFixedString(int32)>& GetItemLabel, const char* ItemIcon, FFixedString* OutCreatedText)
    {
        int32 Result = Constants::kIndexNone;
        if (OutCreatedText != nullptr)
        {
            OutCreatedText->Reset();
        }

        const auto WithIcon = [ItemIcon](const char* Text)
        {
            FFixedString Row;
            if (ItemIcon != nullptr)
            {
                Row = ItemIcon;
                Row += "  ";
            }
            Row += Text;
            return Row;
        };

        FitOpenCombo(StrId, ItemCount, GetItemLabel,
            ItemIcon != nullptr ? ImGui::CalcTextSize(ItemIcon).x + ImGui::GetStyle().ItemInnerSpacing.x * 2.0f : 0.0f);

        // Mirror the chosen item's icon into the closed preview so it matches the open list.
        const FFixedString PreviewStr = CurrentIndex != Constants::kIndexNone ? WithIcon(Preview) : FFixedString(Preview);
        if (ImGui::BeginCombo(StrId, *PreviewStr, ImGuiComboFlags_HeightLargest))
        {
            DrawSearchedRows(ItemCount, ImGui::GetTextLineHeight(), GetItemLabel, [&](int32 Index, const FFixedString& Label, bool bTaken)
            {
                const bool bSelected = Index == CurrentIndex;
                if (ImGui::Selectable(*WithIcon(*Label), bSelected) || bTaken)
                {
                    Result = Index;
                    ImGui::CloseCurrentPopup();
                }
                if (bSelected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }, OutCreatedText);
            ImGui::EndCombo();
        }

        return Result;
    }

    int32 SearchableCheckCombo(const char* StrId, const char* Preview, int32 ItemCount, const TFunction<FFixedString(int32)>& GetItemLabel, const TFunction<bool(int32)>& IsChecked)
    {
        int32 Toggled = Constants::kIndexNone;
        FitOpenCombo(StrId, ItemCount, GetItemLabel, ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
        if (ImGui::BeginCombo(StrId, Preview, ImGuiComboFlags_HeightLargest))
        {
            DrawSearchedRows(ItemCount, ImGui::GetFrameHeight(), GetItemLabel, [&](int32 Index, const FFixedString& Label, bool bTaken)
            {
                bool bChecked = IsChecked(Index);
                if (ImGui::Checkbox(*Label, &bChecked) || bTaken)
                {
                    Toggled = Index;
                }
            });
            ImGui::EndCombo();
        }
        return Toggled;
    }

    bool AssetReferenceCombo(const char* StrId, CClass* FilterClass, FGuid& InOutGUID, const char* ItemIcon)
    {
        if (FilterClass == nullptr)
        {
            return false;
        }

        // A closed combo only shows the current asset, so the registry scan waits until the list is open.
        if (!IsSearchableComboOpen(StrId))
        {
            const FAssetDataPtr Current = InOutGUID.IsValid() ? FAssetRegistry::Get().GetAssetByGUID(InOutGUID) : nullptr;
            const char* ClosedPreview = Current != nullptr ? *Current->AssetName : "Select an asset...";
            SearchableCombo(StrId, ClosedPreview, 0, Current != nullptr ? 0 : Constants::kIndexNone, [](int32) { return FFixedString(); }, ItemIcon);
            return false;
        }

        // Every asset whose class is-a FilterClass, sorted by name, with the class test memoized since a project has few classes.
        THashMap<FName, bool> ClassMatches;
        TVector<FAssetDataPtr> Assets = FAssetRegistry::Get().FindByPredicate([FilterClass, &ClassMatches](const FAssetData& Data)
        {
            auto Known = ClassMatches.Find(Data.AssetClass);
            if (Known == nullptr)
            {
                CClass* DataClass = FindObject<CClass>(Data.AssetClass);
                Known = &ClassMatches.FindOrAdd(Data.AssetClass, DataClass != nullptr && DataClass->IsChildOf(FilterClass));
            }
            return (*Known);
        });

        Algo::Sort(Assets, [](const FAssetDataPtr& A, const FAssetDataPtr& B)
        {
            return strcmp(*A->AssetName, *B->AssetName) < 0;
        });

        int32 CurrentIndex = Constants::kIndexNone;
        for (int32 i = 0; i < Assets.Num(); ++i)
        {
            if (Assets[i]->AssetGUID == InOutGUID)
            {
                CurrentIndex = i;
                break;
            }
        }

        const char* Preview = (CurrentIndex != Constants::kIndexNone) ? *Assets[CurrentIndex]->AssetName : "Select an asset...";

        const int32 Picked = SearchableCombo(StrId, Preview, Assets.Num(), CurrentIndex,
            [&Assets](int32 Index) { return FFixedString(*Assets[Index]->AssetName); }, ItemIcon);

        if (Picked != Constants::kIndexNone && Picked != CurrentIndex)
        {
            InOutGUID = Assets[Picked]->AssetGUID;
            return true;
        }
        return false;
    }

    bool ClassCombo(const char* StrId, CClass* BaseClass, CClass*& InOutClass, bool bAllowNone, const char* ItemIcon)
    {
        // A closed combo only shows the current class, so the object walk waits until the list is open.
        if (!IsSearchableComboOpen(StrId))
        {
            const FFixedString ClosedPreview = InOutClass ? FFixedString(*InOutClass->GetName())
                                                          : FFixedString(bAllowNone ? "None" : "Select a class...");
            SearchableCombo(StrId, *ClosedPreview, 0, (InOutClass != nullptr || bAllowNone) ? 0 : Constants::kIndexNone,
                [](int32) { return FFixedString(); }, ItemIcon);
            return false;
        }

        TVector<CClass*> Candidates;
        CClass* Root = BaseClass != nullptr ? BaseClass : CObject::StaticClass();
        if (Root->CanInstantiate())
        {
            Candidates.Add(Root);
        }
        Root->ForEachSubclass([&Candidates](CClass* Candidate) { Candidates.Add(Candidate); });

        Algo::Sort(Candidates, [](CClass* A, CClass* B)
        {
            return strcmp(*A->GetName(), *B->GetName()) < 0;
        });

        // "None" occupies index 0 when allowed, so every candidate sits one slot further along.
        const int32 Offset = bAllowNone ? 1 : 0;

        int32 CurrentIndex = bAllowNone ? 0 : Constants::kIndexNone;
        for (int32 i = 0; i < Candidates.Num(); ++i)
        {
            if (Candidates[i] == InOutClass)
            {
                CurrentIndex = i + Offset;
                break;
            }
        }

        // Copied, since operator* hands back a rotating buffer the per-item labels below would overwrite.
        const FFixedString Preview = InOutClass ? FFixedString(*InOutClass->GetName())
                                                : FFixedString(bAllowNone ? "None" : "Select a class...");

        const int32 Picked = SearchableCombo(StrId, *Preview, Candidates.Num() + Offset, CurrentIndex,
            [&Candidates, Offset](int32 Index) -> FFixedString
            {
                return (Index < Offset) ? FFixedString("None") : FFixedString(*Candidates[Index - Offset]->GetName());
            }, ItemIcon);

        if (Picked != Constants::kIndexNone && Picked != CurrentIndex)
        {
            InOutClass = (Picked < Offset) ? nullptr : Candidates[Picked - Offset];
            return true;
        }
        return false;
    }

    bool StructCombo(const char* StrId, CStruct* BaseStruct, CStruct*& InOutStruct, bool bAllowNone, const char* ItemIcon, bool bIncludeBase)
    {
        // A closed combo only shows the current struct, so the object walk waits until the list is open.
        if (!IsSearchableComboOpen(StrId))
        {
            const FFixedString ClosedPreview = InOutStruct ? FFixedString(*InOutStruct->GetName())
                                                           : FFixedString(bAllowNone ? "None" : "Select a type...");
            SearchableCombo(StrId, *ClosedPreview, 0, (InOutStruct != nullptr || bAllowNone) ? 0 : Constants::kIndexNone,
                [](int32) { return FFixedString(); }, ItemIcon);
            return false;
        }

        TVector<CStruct*> Candidates = GatherInstancableStructSubtypes(BaseStruct, bIncludeBase);

        Algo::Sort(Candidates, [](CStruct* A, CStruct* B)
        {
            return strcmp(*A->GetName(), *B->GetName()) < 0;
        });

        const int32 Offset = bAllowNone ? 1 : 0;

        int32 CurrentIndex = bAllowNone ? 0 : Constants::kIndexNone;
        for (int32 i = 0; i < Candidates.Num(); ++i)
        {
            if (Candidates[i] == InOutStruct)
            {
                CurrentIndex = i + Offset;
                break;
            }
        }

        // Copied for the same reason ClassCombo copies, since operator* reuses a thread-local buffer.
        const FFixedString Preview = InOutStruct ? FFixedString(*InOutStruct->GetName())
                                                 : FFixedString(bAllowNone ? "None" : "Select a type...");

        const int32 Picked = SearchableCombo(StrId, *Preview, Candidates.Num() + Offset, CurrentIndex,
            [&Candidates, Offset](int32 Index) -> FFixedString
            {
                return (Index < Offset) ? FFixedString("None") : FFixedString(*Candidates[Index - Offset]->GetName());
            }, ItemIcon);

        if (Picked != Constants::kIndexNone && Picked != CurrentIndex)
        {
            InOutStruct = (Picked < Offset) ? nullptr : Candidates[Picked - Offset];
            return true;
        }
        return false;
    }

    ImTextureRef ToImTextureRef(const RHI::FManagedTexture& Texture)
    {
        return ToImTextureRef(Texture.IsValid() ? Texture.SampledSlot : RHI::kInvalidHeapSlot);
    }

    ImTextureRef ToImTextureRef(FStringView Path)
    {
		#if WITH_EDITOR
        return Render().GetImGuiRenderer()->GetOrCreateImTexture(Path);
		#else
    	return {};
		#endif
    }

    ImTextureRef ToImTextureRef(uint32 ResourceID)
    {
        if (ResourceID == RHI::kInvalidHeapSlot)
        {
            ResourceID = RHI::Textures::DefaultResourceID();
        }
        return ImTextureRef((ImTextureID)ResourceID);
    }

    FString FormatSize(size_t Bytes)
    {
        const char* Suffixes[] = { "B", "KB", "MB", "GB" };
        double Size = static_cast<double>(Bytes);
        int Suffix = 0;

        while (Size >= 1024.0 && Suffix < 3)
        {
            Size /= 1024.0;
            ++Suffix;
        }
    	FString Value;
    	AppendFormat(Value, "{:.2f} {}", Size, Suffixes[Suffix]);
        return Value;
    }

    namespace
    {
        // Transparent is the point, since painting the child background drew a seam against the bar.
        bool BeginTitleBarMenuSection(const ImVec2& Position, const ImVec2& Size)
        {
            ImGui::SetCursorPos(Position);

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_MenuBarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

            // Taller content then overhangs the text row, and menu popups open flush against the bar.
            const ImGuiStyle& Style = ImGui::GetStyle();
            const float PaddingY = Math::Max(Style.FramePadding.y, (Size.y - ImGui::GetFontSize()) * 0.5f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Style.FramePadding.x, PaddingY));

            const bool bVisible = ImGui::BeginChild("##MenuSection", Size, ImGuiChildFlags_None, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_MenuBar);

            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(2);

            return bVisible;
        }
    }

    float FApplicationTitleBar::GetHeight()
    {
        return UnscaledBarHeight * GetUIScale();
    }

    float FApplicationTitleBar::GetWindowControlsWidth()
    {
        return UnscaledButtonWidth * 3.0f * GetUIScale();
    }

    float FApplicationTitleBar::GetContentRowHeight()
    {
        return ImGui::GetTextLineHeight();
    }

    void FApplicationTitleBar::DrawWindowControls()
    {
        FWindow* Window = Windowing::GetPrimaryWindowHandle();
        if (Window == nullptr)
        {
            return;
        }

        // Their hit boxes reach the window edge, which is what the OS does and what Fitts' law wants.
        const ImVec2 ButtonSize(UnscaledButtonWidth * GetUIScale(), GetHeight());
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        const ImVec4 TextColor = EditorColors::TextPrimary();

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));

        auto ControlButton = [&](const char* ID, const char* Icon, ImU32 HoverFill, ImU32 HeldFill)
        {
            const bool bPressed = ImGui::InvisibleButton(ID, ButtonSize);
            const bool bHovered = ImGui::IsItemHovered();
            const ImVec2 Min = ImGui::GetItemRectMin();
            const ImVec2 Max = ImGui::GetItemRectMax();
            if (bHovered)
            {
                DrawList->AddRectFilled(Min, Max, ImGui::IsItemActive() ? HeldFill : HoverFill);
            }

            DrawList->AddText(CenteredIconPos(Icon, Min, Max), EditorColors::U32(EditorColors::WithAlpha(TextColor, bHovered ? 1.0f : 0.62f)), Icon);
            ImGui::SameLine();
            return bPressed;
        };

        const ImU32 HoverFill = IM_COL32(255, 255, 255, 22);
        const ImU32 HeldFill  = IM_COL32(255, 255, 255, 36);

        if (ControlButton("##Minimize", LE_ICON_WINDOW_MINIMIZE, HoverFill, HeldFill))
        {
            Window->Minimize();
        }

        const bool bMaximized = Window->IsWindowMaximized();
        if (ControlButton("##Restore", bMaximized ? LE_ICON_WINDOW_RESTORE : LE_ICON_WINDOW_MAXIMIZE, HoverFill, HeldFill))
        {
            if (bMaximized)
            {
                Window->Restore();
            }
            else
            {
                Window->Maximize();
            }
        }

        if (ControlButton("##Close", LE_ICON_WINDOW_CLOSE, IM_COL32(196, 43, 28, 255), IM_COL32(160, 32, 22, 255)))
        {
            FApplication::RequestExit();
        }

        ImGui::PopStyleVar();
    }

    void FApplicationTitleBar::Draw(TFunction<void()>&& MenuSectionDrawFunction, TFunction<void()>&& InfoSectionDrawFunction, float InfoSectionWidth)
    {
        Rect = FVector4(0.0f);

        // Fonts/style scale with DPI, so the bar's fixed pixel sizes must too.
        const float Scale          = GetUIScale();
        const float BarHeight      = GetHeight();
        const float Padding        = UnscaledSectionPadding * Scale;
        const float ControlsWidth  = GetWindowControlsWidth();

        // Sections are positioned by hand and span the full height, so the bar carries no padding.
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        const bool bBarVisible = ImGui::BeginViewportSideBar("##ApplicationTitleBar", ImGui::GetMainViewport(),
            ImGuiDir_Up, BarHeight, ImGuiWindowFlags_NoDecoration);
        ImGui::PopStyleVar(2);

        if (!bBarVisible)
        {
            ImGui::End();
            return;
        }

        const ImVec2 BarPos  = ImGui::GetWindowPos();
        const ImVec2 BarSize = ImGui::GetWindowSize();
        Rect = FVector4(BarPos.x, BarPos.y, BarSize.x, BarSize.y);

        // Nothing is sized from a constant, so a long project name is bounded by the window.
        const float ControlsX = Math::Max(0.0f, BarSize.x - ControlsWidth);

        const float MaxInfoWidth = Math::Max(0.0f, ControlsX - Padding * 2.0f);
        const float InfoWidth    = Math::Min(InfoSectionWidth, MaxInfoWidth);
        const float InfoX        = ControlsX - Padding - InfoWidth;

        const float MenuX     = Padding;
        const float MenuWidth = Math::Max(0.0f, InfoX - Padding - MenuX);

        // A child with a menu bar reports its origin below it, so an absolute Y would push menus off.
        const float RowOffsetY = ImFloor((BarHeight - GetContentRowHeight()) * 0.5f);

        if (MenuSectionDrawFunction && MenuWidth > 0.0f)
        {
            const bool bVisible = BeginTitleBarMenuSection(ImVec2(MenuX, 0.0f), ImVec2(MenuWidth, BarHeight));
            if (bVisible)
            {
                // BeginMenu places text below and popups above the cursor by the frame padding, so both are aligned through it.
                const float FramePaddingY = ImGui::GetStyle().FramePadding.y;
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(16.0f * Scale, 8.0f * Scale));
                ImGui::PushStyleVarY(ImGuiStyleVar_FramePadding, Math::Max(0.0f, RowOffsetY - FramePaddingY));
                const bool bMenuBar = ImGui::BeginMenuBar();
                ImGui::PopStyleVar();
                if (bMenuBar)
                {
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + Math::Min(FramePaddingY, RowOffsetY));
                    MenuSectionDrawFunction();
                    ImGui::EndMenuBar();
                }
                ImGui::PopStyleVar();
            }
            ImGui::EndChild();
        }

        // Drawn into the bar itself, since a child window per section cost more than what it held.
        if (InfoSectionDrawFunction && InfoWidth > 0.0f)
        {
            ImGui::SetCursorPos(ImVec2(InfoX, RowOffsetY));
            ImGui::PushClipRect(BarPos + ImVec2(InfoX, 0.0f), BarPos + ImVec2(InfoX + InfoWidth, BarHeight), true);
            InfoSectionDrawFunction();
            ImGui::PopClipRect();
        }

        ImGui::SetCursorPos(ImVec2(ControlsX, 0.0f));
        DrawWindowControls();

        // Frees the sections from having to reserve a fixed drag gap between them.
        if (FWindow* MainWindow = Windowing::TryGetPrimaryWindowHandle())
        {
            const bool bOverBar    = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
            const bool bOverWidget = ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive();
            MainWindow->SetTitleBarHovered(bOverBar && !bOverWidget);
        }

        ImGui::End();
    }
}
