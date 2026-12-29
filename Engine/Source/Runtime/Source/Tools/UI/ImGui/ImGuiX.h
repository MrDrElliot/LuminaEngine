#pragma once

#include "Containers/StringFormat.h"
#include <iterator>
#include "imgui.h"
#include "imgui_internal.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/Function.h"
#include "Core/LuminaMacros.h"
#include "Core/Math/Math.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Platform/GenericPlatform.h"
#include "Renderer/RHITexture.h"

namespace Lumina
{
    class CClass;
    class CStruct;
    class CTexture;
}

namespace Lumina::ImGuiX
{
    // Editor UI scale (monitor DPI times bias). Multiply hardcoded pixel sizes by this to stay aligned.
    RUNTIME_API float GetUIScale();

    // Set by the ImGui renderer whenever the scale is (re)resolved.
    RUNTIME_API void SetUIScale(float Scale);

    // The engine's menu look, a rounded padded popup, pushed before the popup or the menu bar that opens it.
    RUNTIME_API void PushMenuWindowStyle();
    RUNTIME_API void PopMenuWindowStyle();

    // Soft accent rows with rounded highlights, for the items inside a popup or a whole menu bar and its dropdowns.
    RUNTIME_API void PushMenuItemStyle();
    RUNTIME_API void PopMenuItemStyle();

    // Runs drawing code the engine does not own, closing whatever it leaves open instead of asserting on it.
    RUNTIME_API void DrawGuarded(TFunctionRef<void()> Draw);

    RUNTIME_API void TextTooltip_Internal(FStringView String);
    RUNTIME_API void TextColoredUnformatted(const ImVec4& Color, const FFixedString& String);

    // Text cut at a whole character and ended with an ellipsis when it is wider than MaxWidth in this font and size.
    RUNTIME_API FString FitText(ImFont* Font, float FontSize, FStringView Text, float MaxWidth);

    // Formatting waits for the hover, since most of these sit on items nobody is pointing at.
    template<typename... TArgs>
    void TextTooltip(Fmt::TFormatString<std::decay_t<TArgs>...> Fmt, TArgs&&... Args)
    {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            return;
        }
        FFixedString Buffer;
        AppendFormat(Buffer, Fmt, std::forward<TArgs>(Args)...);
        TextTooltip_Internal(Buffer);
    }

    // Wrapped tooltip for help text longer than a few words; auto-wraps at ~35em.
    RUNTIME_API void WrappedTooltip_Internal(FStringView String);

    template<typename... TArgs>
    void WrappedTooltip(Fmt::TFormatString<std::decay_t<TArgs>...> Fmt, TArgs&&... Args)
    {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            return;
        }
        FFixedString Buffer;
        AppendFormat(Buffer, Fmt, std::forward<TArgs>(Args)...);
        WrappedTooltip_Internal(Buffer);
    }

    // Inline `(?)` icon that shows a wrapped tooltip on hover. Place after a label or control.
    RUNTIME_API void HelpMarker(FStringView Help);

    // Same as HelpMarker but with a custom leading icon (e.g. LE_ICON_INFORMATION_OUTLINE).
    RUNTIME_API void HelpMarkerIcon(const char* Icon, FStringView Help);

    template <typename TString>
    int StringInputResizeCallback(ImGuiInputTextCallbackData* Data)
    {
        if (Data->EventFlag == ImGuiInputTextFlags_CallbackResize)
        {
            TString* String = static_cast<TString*>(Data->UserData);
            String->SetLen(static_cast<size_t>(Data->BufTextLen));
            Data->Buf = String->GetData();
        }
        return 0;
    }

    // Never hand ImGui a string's max_size(); that is the type's theoretical limit, not its writable bytes.
    template <typename TString>
    bool InputText(const char* Label, TString& String, ImGuiInputTextFlags Flags = ImGuiInputTextFlags_None, const char* Hint = nullptr)
    {
        return ImGui::InputTextWithHint(Label, Hint, String.GetData(), String.GetCapacity() + 1,
            Flags | ImGuiInputTextFlags_CallbackResize, &StringInputResizeCallback<TString>, &String);
    }

    template <typename... TArgs>
    void Text(Fmt::TFormatString<std::decay_t<TArgs>...> Fmt, TArgs&&... Args)
    {
        FFixedString Buffer;
        AppendFormat(Buffer, Fmt, std::forward<TArgs>(Args)...);
        ImGui::TextUnformatted(*Buffer);
    }
    
    RUNTIME_API void TextUnformatted(FStringView String);
    
    template <typename... TArgs>
    void TextColored(const ImVec4& Color, Fmt::TFormatString<std::decay_t<TArgs>...> fmt, TArgs&&... Args)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, Color);
        ImGui::TextUnformatted(*Format(fmt, std::forward<TArgs>(Args)...));
        ImGui::PopStyleColor();
    }
    
    template <typename... TArgs>
    void TextWrapped(Fmt::TFormatString<std::decay_t<TArgs>...> fmt, TArgs&&... Args)
    {
        ImGuiContext& g = *GImGui;
        const bool bNeedBackup = (g.CurrentWindow->DC.TextWrapPos < 0.0f);
        if (bNeedBackup)
        {
            ImGui::PushTextWrapPos(0.0f);
        }
        
        Text(std::forward<decltype(fmt)>(fmt), std::forward<TArgs>(Args)...);
        
        if (bNeedBackup)
        {
            ImGui::PopTextWrapPos();
        }
    }
    
    RUNTIME_API bool ButtonEx(char const* pIcon, char const* pLabel, ImVec2 const& size = ImVec2( 0, 0 ), const ImColor& backgroundColor = ImGui::ColorConvertFloat4ToU32( ImGui::GetStyle().Colors[ImGuiCol_Button] ), const ImColor& iconColor = ImGui::ColorConvertFloat4ToU32( ImGui::GetStyle().Colors[ImGuiCol_Text] ), const ImColor& foregroundColor = ImGui::ColorConvertFloat4ToU32( ImGui::GetStyle().Colors[ImGuiCol_Text] ), bool shouldCenterContents = false );

    enum class EButtonTone : uint8
    {
        Neutral,
        Primary,
        Danger,
    };

    // Tinted from the editor palette but kept close to a plain button, so a dialog's main action reads without shouting.
    RUNTIME_API bool ToneButton(const char* Label, EButtonTone Tone, const ImVec2& Size = ImVec2(0, 0));

    // The width ImGui::Button gives this label, never less than MinWidth.
    RUNTIME_API float ButtonWidth(const char* Label, float MinWidth = 0.0f);

    // Moves the cursor so content of this width ends flush with the right edge of the content region.
    RUNTIME_API void AlignRight(float ContentWidth);

    // Shows the mixed state while only some are checked, and returns true with the value to apply to all when clicked.
    RUNTIME_API bool SelectAllCheckbox(const char* Label, uint32 NumChecked, uint32 NumTotal, bool& bOutCheckAll);
    RUNTIME_API bool ToggleSwitch(const char* Label, bool* Value);

    // Count equal segments picked by click, drag or Left/Right, true on the frame the pick changes; an *Index out of range highlights none.
    RUNTIME_API bool SegmentedControl(const char* Label, int32* Index, const char* const Items[], int32 Count, float Width = 0.0f);

    // Top-left position that centers a lone icon glyph in a rectangle: on its advance across, and on its ink vertically.
    RUNTIME_API ImVec2 CenteredIconPos(const char* Icon, const ImVec2& Min, const ImVec2& Max);

    inline bool FlatButton( char const* pLabel, ImVec2 const& size = ImVec2( 0, 0 ), const ImColor& foregroundColor = ImGui::ColorConvertFloat4ToU32( ImGui::GetStyle().Colors[ImGuiCol_Text] ) )
    {
        return ButtonEx( nullptr, pLabel, size, ImColor(0), ImColor(0), ImGui::ColorConvertFloat4ToU32(ImGui::GetStyle().Colors[ImGuiCol_Text]));
    }

    inline bool IconButton(char const* pIcon, char const* pLabel, const ImColor& iconColor = ImGui::ColorConvertFloat4ToU32( ImGui::GetStyle().Colors[ImGuiCol_Text] ), ImVec2 const& size = ImVec2(0, 0), bool shouldCenterContents = false )
    {
        return ButtonEx(pIcon, pLabel, size, ImGui::ColorConvertFloat4ToU32(ImGui::GetStyle().Colors[ImGuiCol_Button]), iconColor, ImGui::ColorConvertFloat4ToU32(ImGui::GetStyle().Colors[ImGuiCol_Text]), shouldCenterContents);
    }

    enum class ESliderFlags : uint32
    {
        None         = 0,
        FillGradient = 1 << 0,   // sweep the filled track between FillColor and FillColorEnd
        ValueOnHover = 1 << 1,   // show the formatted value in a tooltip while hovered or active
        AlwaysValue  = 1 << 2,   // always draw the formatted value, right-aligned over the track
        Glow         = 1 << 3,   // soft halo behind the knob
        ReadOnly     = 1 << 4,   // render normally but ignore input
        Logarithmic  = 1 << 5,   // even steps per decade, for ranges such as sizes that span several orders of magnitude
    };

    ENUM_CLASS_FLAGS(ESliderFlags);

    // Visual overrides; any color left at 0 is derived from the active theme.
    struct FSliderStyle
    {
        float TrackHeight      = 6.0f;   // unscaled; multiplied by GetUIScale()
        float KnobRadius       = 9.0f;   // unscaled; multiplied by GetUIScale()
        ImU32 TrackColor       = 0;
        ImU32 FillColor        = 0;
        ImU32 FillColorEnd     = 0;      // gradient end, used when FillGradient is set
        ImU32 KnobColor        = 0;
        ImU32 KnobColorHovered = 0;
    };

    RUNTIME_API bool SliderFloat(const char* Label, float* Value, float Min, float Max, ESliderFlags Flags = ESliderFlags::None, const char* Format = "%.2f", const FSliderStyle* Style = nullptr);
    RUNTIME_API bool SliderInt(const char* Label, int32* Value, int32 Min, int32 Max, ESliderFlags Flags = ESliderFlags::None, const char* Format = "%d", const FSliderStyle* Style = nullptr);
    
    // Filter input with a trailing clear button. Returns true when the text changed, including via the button.
    RUNTIME_API bool SearchBar(const char* StrId, ImGuiTextFilter& Filter, const char* Hint = nullptr, float Width = 0.0f);

    // ImGuiTextFilter only splits on commas, so this treats spaces as separators too and requires every word.
    RUNTIME_API bool PassSearchFilter(FStringView Query, FStringView Text);
    RUNTIME_API bool PassSearchFilter(const ImGuiTextFilter& Filter, FStringView Text);

    // Pass OutCreatedText to let the user add entries, and that pick lands there while the return stays Constants::kIndexNone.
    RUNTIME_API int32 SearchableCombo(const char* StrId, const char* Preview, int32 ItemCount, int32 CurrentIndex, const TFunction<FFixedString(int32)>& GetItemLabel, const char* ItemIcon = nullptr, FFixedString* OutCreatedText = nullptr);

    // A list of items that are each on or off, which stays open while they are clicked. Returns the one to flip.
    RUNTIME_API int32 SearchableCheckCombo(const char* StrId, const char* Preview, int32 ItemCount, const TFunction<FFixedString(int32)>& GetItemLabel, const TFunction<bool(int32)>& IsChecked);

    // Whether that combo's list is open, so a caller can skip gathering items nobody can see.
    RUNTIME_API bool IsSearchableComboOpen(const char* StrId);

    // Picks a registry asset of FilterClass into InOutGUID and returns true when it changes.
    RUNTIME_API bool AssetReferenceCombo(const char* StrId, CClass* FilterClass, FGuid& InOutGUID, const char* ItemIcon = nullptr);

    // Picks a loaded class deriving from BaseClass into InOutClass, and bAllowNone adds an entry that clears it.
    RUNTIME_API bool ClassCombo(const char* StrId, CClass* BaseClass, CClass*& InOutClass, bool bAllowNone = true, const char* ItemIcon = nullptr);

    // Same, over structs that is-a BaseStruct. BaseStruct itself is listed only with bIncludeBase.
    RUNTIME_API bool StructCombo(const char* StrId, CStruct* BaseStruct, CStruct*& InOutStruct, bool bAllowNone = true, const char* ItemIcon = nullptr, bool bIncludeBase = false);
    
    RUNTIME_API ImTextureRef ToImTextureRef(FStringView Path);
    // Direct new-heap ResourceID (scene display targets sample the global heap). ~0u -> placeholder.
    RUNTIME_API ImTextureRef ToImTextureRef(uint32 ResourceID);
    RUNTIME_API ImTextureRef ToImTextureRef(const RHI::FManagedTexture& Texture);

    RUNTIME_API FString FormatSize(size_t Bytes);

    /**
     * Switches subsequent images in this draw list into HDR-preview mode.
     */
    RUNTIME_API void BeginHDRPreview(ImDrawList* DrawList, float ExposureStops);
    RUNTIME_API void EndHDRPreview(ImDrawList* DrawList);

    // Presents the following images the way Texture's samples should look, so a texture asset reads as its source image.
    RUNTIME_API void BeginTextureDisplay(ImDrawList* DrawList, const CTexture* Texture, float ExposureStops = 0.0f, bool bToneMapHDR = true);
    RUNTIME_API void EndTextureDisplay(ImDrawList* DrawList);

    // ImGui::Image of a texture asset, wrapped in BeginTextureDisplay.
    RUNTIME_API void TextureImage(const CTexture* Texture, const ImVec2& Size, const ImVec2& UV0 = ImVec2(0.0f, 0.0f), const ImVec2& UV1 = ImVec2(1.0f, 1.0f));

    // Draws the following images as a scene's display image, opaque, so the HDR highlight gain in its alpha reaches the window.
    RUNTIME_API void BeginSceneDisplay(ImDrawList* DrawList);
    RUNTIME_API void EndSceneDisplay(ImDrawList* DrawList);

    /**
     * Draws the following images as one slice of a Texture2DArray.
     */
    RUNTIME_API void BeginArrayPreview(ImDrawList* DrawList, uint32 Slice, bool bEncodeLinear = false);
    RUNTIME_API void EndArrayPreview(ImDrawList* DrawList);

    namespace Detail
    {
        // Mirrors IMGUI_DISPLAY_* in Includes/ImGuiCommon.slang.
        constexpr uint32 GDisplayModeDirect = 0u;
        constexpr uint32 GDisplayModeHDR    = 1u;
        constexpr uint32 GDisplayModeLinear = 2u;
        constexpr uint32 GDisplayModeScene  = 3u;
        constexpr uint32 GDisplayModeNormalMap = 4u;

        // Mirrors FImGuiDraw's display fields in Includes/ImGuiCommon.slang.
        struct FImGuiDisplayState
        {
            uint32 DisplayMode = 0;     // IMGUI_DISPLAY_*
            float  Exposure    = 1.0f;  // linear multiplier
            uint32 ArraySlice  = 0;     // layer to sample, bIsArray only
            uint32 bIsArray    = 0;     // 0 = Texture2D, 1 = Texture2DArray
        };

        // Marker the renderer matches on ImDrawCmd::UserCallback, and going through the draw list keeps state ordered across docked windows and viewports.
        RUNTIME_API ImDrawCallback GetDisplayStateCallback();
    }

    namespace Notifications
    {
        enum class EType
        {
            None,
            Success,
            Warning,
            Error,
            Info,
        };


        RUNTIME_API void NotifyInternal(EType Type, FStringView Msg);

        // Lifts the notification stack above the bottom edge, so toasts clear the open footer drawer.
        RUNTIME_API void SetBottomInset(float Pixels);

        template <typename... TArgs>
        void NotifyInfo(Fmt::TFormatString<std::decay_t<TArgs>...> fmt, TArgs&&... Args)
        {
            FFixedString MessageStr;
            AppendFormat(MessageStr, fmt, Forward<TArgs>(Args)...);
            NotifyInternal(EType::Info, MessageStr);
        }

        template <typename... TArgs>
        void NotifySuccess(Fmt::TFormatString<std::decay_t<TArgs>...> fmt, TArgs&&... Args)
        {
            FFixedString MessageStr;
            AppendFormat(MessageStr, fmt, Forward<TArgs>(Args)...);
            NotifyInternal(EType::Success, MessageStr);
        }

        template <typename... TArgs>
        void NotifyWarning(Fmt::TFormatString<std::decay_t<TArgs>...> fmt, TArgs&&... Args)
        {
            FFixedString MessageStr;
            AppendFormat(MessageStr, fmt, Forward<TArgs>(Args)...);
            NotifyInternal(EType::Warning, MessageStr);
        }

        template <typename... TArgs>
        void NotifyError(Fmt::TFormatString<std::decay_t<TArgs>...> fmt, TArgs&&... Args)
        {
            FFixedString MessageStr;
            AppendFormat(MessageStr, fmt, Forward<TArgs>(Args)...);
            NotifyInternal(EType::Error, MessageStr);
        }
    }
    
    // Stand-in for the OS title bar, and every pixel not covered by a widget is reported as caption so the whole bar drags.
    class RUNTIME_API FApplicationTitleBar
    {
    public:

        // Only the info section is measured by the caller, and the menu section takes all remaining width.
        void Draw(TFunction<void()>&& MenuSectionDrawFunction = TFunction<void()>(),
                  TFunction<void()>&& InfoSectionDrawFunction = TFunction<void()>(),
                  float InfoSectionWidth = 0.0f);

        // Screen space rectangle (X, Y, Width, Height) of the bar, as of the last Draw.
        const FVector4& GetScreenRectangle() const { return Rect; }

        // Scaled bar height. Valid before Draw, so callers can reserve space up front.
        static float GetHeight();

        // Scaled width of the minimize/maximize/close cluster.
        static float GetWindowControlsWidth();

        // Taller content such as icons should center on this height, since the menu cursor is not on the text row.
        static float GetContentRowHeight();

    private:

        static void DrawWindowControls();

        // Design metrics in unscaled pixels; multiply by the UI scale before use.
        static constexpr float UnscaledButtonWidth     = 45.0f;
        static constexpr float UnscaledBarHeight       = 40.0f;
        static constexpr float UnscaledSectionPadding  = 8.0f;

        FVector4 Rect = FVector4(0.0f);
    };
    
}
