#pragma once

#include "Config/GameUserSettings.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "GameUserSettingsLibrary.generated.h"

namespace Lumina
{
    // What a settings menu needs. Setters only stage a value, ApplySettings makes them take effect, SaveSettings keeps them.
    namespace GameUserSettings
    {
        FUNCTION()
        RUNTIME_API EWindowMode GetWindowMode();

        FUNCTION()
        RUNTIME_API void SetWindowMode(EWindowMode Mode);

        // Zero means the monitor's own resolution.
        FUNCTION()
        RUNTIME_API FIntVector2 GetResolution();

        FUNCTION()
        RUNTIME_API void SetResolution(FIntVector2 Resolution);

        // Zero picks the highest rate the resolution offers. Only exclusive fullscreen reads it.
        FUNCTION()
        RUNTIME_API int32 GetRefreshRate();

        FUNCTION()
        RUNTIME_API void SetRefreshRate(int32 RefreshRate);

        // How many resolution and refresh rate pairs the game's monitor offers.
        FUNCTION()
        RUNTIME_API int32 GetDisplayModeCount();

        // Widest first, and a list of structs does not cross to C#, so a menu walks them by index.
        FUNCTION()
        RUNTIME_API SDisplayMode GetDisplayMode(int32 Index);

        FUNCTION()
        RUNTIME_API bool GetVSync();

        FUNCTION()
        RUNTIME_API void SetVSync(bool bEnabled);

        FUNCTION()
        RUNTIME_API EHDROutput GetHDROutput();

        FUNCTION()
        RUNTIME_API void SetHDROutput(EHDROutput Mode);

        // Brightness of the UI and SDR white in HDR, where 0 follows the operating system.
        FUNCTION()
        RUNTIME_API float GetHDRPaperWhiteNits();

        FUNCTION()
        RUNTIME_API void SetHDRPaperWhiteNits(float Nits);

        // Whether the game presents HDR10 right now, so a menu can hide its HDR options on an SDR display.
        FUNCTION()
        RUNTIME_API bool IsHDROutputActive();

        // Zero is unlimited.
        FUNCTION()
        RUNTIME_API int32 GetFrameRateLimit();

        FUNCTION()
        RUNTIME_API void SetFrameRateLimit(int32 FramesPerSecond);

        FUNCTION()
        RUNTIME_API EQualityLevel GetQuality(EScalabilityGroup Group);

        FUNCTION()
        RUNTIME_API void SetQuality(EScalabilityGroup Group, EQualityLevel Level);

        // Custom when the groups disagree.
        FUNCTION()
        RUNTIME_API EQualityLevel GetOverallQuality();

        // Sets every group, where Default hands each back to the project's own configuration.
        FUNCTION()
        RUNTIME_API void SetOverallQuality(EQualityLevel Level);

        // Off hands anti-aliasing and render resolution back to the project's renderer settings; every setter below turns it on.
        FUNCTION()
        RUNTIME_API bool GetOverrideAntiAliasing();

        FUNCTION()
        RUNTIME_API void SetOverrideAntiAliasing(bool bOverride);

        FUNCTION()
        RUNTIME_API EAntiAliasingMethod GetAntiAliasing();

        FUNCTION()
        RUNTIME_API void SetAntiAliasing(EAntiAliasingMethod Method);

        FUNCTION()
        RUNTIME_API ERenderResolution GetRenderResolution();

        FUNCTION()
        RUNTIME_API void SetRenderResolution(ERenderResolution Resolution);

        // Read while the render resolution is Custom, from 25 to 100.
        FUNCTION()
        RUNTIME_API float GetScreenPercentage();

        FUNCTION()
        RUNTIME_API void SetScreenPercentage(float Percent);

        // Off hands dynamic resolution back to the project's renderer settings; every setter below turns it on.
        FUNCTION()
        RUNTIME_API bool GetOverrideDynamicResolution();

        FUNCTION()
        RUNTIME_API void SetOverrideDynamicResolution(bool bOverride);

        // Lowers the render resolution while the GPU cannot hold the frame rate, and never above what the render resolution asks for.
        FUNCTION()
        RUNTIME_API bool GetDynamicResolution();

        FUNCTION()
        RUNTIME_API void SetDynamicResolution(bool bEnabled);

        // Zero follows the frame rate limit, or the monitor without one.
        FUNCTION()
        RUNTIME_API int32 GetDynamicResolutionFrameRate();

        FUNCTION()
        RUNTIME_API void SetDynamicResolutionFrameRate(int32 FrameRate);

        // The lowest percentage of the display each axis may drop to, from 25 to 100.
        FUNCTION()
        RUNTIME_API float GetDynamicResolutionMinPercentage();

        FUNCTION()
        RUNTIME_API void SetDynamicResolutionMinPercentage(float Percent);

        // The percentage of the display the last frame was drawn at, after the render resolution and dynamic resolution, for a counter on screen.
        FUNCTION()
        RUNTIME_API float GetCurrentRenderPercentage();

        // The methods this machine can run, for a menu to offer, with DLSS listed only where its plugin supports the GPU.
        FUNCTION()
        RUNTIME_API int32 GetAvailableAntiAliasingCount();

        FUNCTION()
        RUNTIME_API EAntiAliasingMethod GetAvailableAntiAliasing(int32 Index);

        //~ Input, laid over the project's authored actions. Rebinding lives in Lumina::Input since it captures a key.

        // A multiplier on mouse look, from 0.01 to 20.
        FUNCTION()
        RUNTIME_API float GetMouseSensitivity();

        FUNCTION()
        RUNTIME_API void SetMouseSensitivity(float Sensitivity);

        // A multiplier on right stick look, from 0.01 to 20.
        FUNCTION()
        RUNTIME_API float GetGamepadLookSensitivity();

        FUNCTION()
        RUNTIME_API void SetGamepadLookSensitivity(float Sensitivity);

        FUNCTION()
        RUNTIME_API bool GetInvertMouseY();

        FUNCTION()
        RUNTIME_API void SetInvertMouseY(bool bInvert);

        FUNCTION()
        RUNTIME_API bool GetInvertGamepadLookY();

        FUNCTION()
        RUNTIME_API void SetInvertGamepadLookY(bool bInvert);

        FUNCTION()
        RUNTIME_API bool GetRawMouseInput();

        FUNCTION()
        RUNTIME_API void SetRawMouseInput(bool bRaw);

        // A toggled digital action flips on each press instead of following the button, such as crouch or aim.
        FUNCTION()
        RUNTIME_API bool IsActionToggled(const FName& Action);

        FUNCTION()
        RUNTIME_API void SetActionToggled(const FName& Action, bool bToggled);

        FUNCTION()
        RUNTIME_API void ApplySettings();

        FUNCTION()
        RUNTIME_API void SaveSettings();

        // Discards staged changes by reading the saved file again, then applies it.
        FUNCTION()
        RUNTIME_API void RevertSettings();

        // Stages the project defaults; ApplySettings and SaveSettings make it stick.
        FUNCTION()
        RUNTIME_API void ResetToDefaults();
    }
}
