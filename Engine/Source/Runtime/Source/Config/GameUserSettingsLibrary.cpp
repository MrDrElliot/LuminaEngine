#include "RuntimePCH.h"
#include "GameUserSettingsLibrary.h"

#include "Core/Windows/Window.h"
#include "Renderer/RenderManager.h"
#include "World/Scene/RenderScene/SceneUpscaler.h"

namespace Lumina
{
    namespace
    {
        constexpr float kMinLookSensitivity = 0.01f;
        constexpr float kMaxLookSensitivity = 20.0f;
    }

    float GameUserSettings::GetMouseSensitivity()
    {
        return CGameUserSettings::Get().Input.MouseSensitivity;
    }

    void GameUserSettings::SetMouseSensitivity(float Sensitivity)
    {
        CGameUserSettings::Get().Input.MouseSensitivity = Math::Clamp(Sensitivity, kMinLookSensitivity, kMaxLookSensitivity);
    }

    float GameUserSettings::GetGamepadLookSensitivity()
    {
        return CGameUserSettings::Get().Input.GamepadLookSensitivity;
    }

    void GameUserSettings::SetGamepadLookSensitivity(float Sensitivity)
    {
        CGameUserSettings::Get().Input.GamepadLookSensitivity = Math::Clamp(Sensitivity, kMinLookSensitivity, kMaxLookSensitivity);
    }

    bool GameUserSettings::GetInvertMouseY()
    {
        return CGameUserSettings::Get().Input.bInvertMouseY;
    }

    void GameUserSettings::SetInvertMouseY(bool bInvert)
    {
        CGameUserSettings::Get().Input.bInvertMouseY = bInvert;
    }

    bool GameUserSettings::GetInvertGamepadLookY()
    {
        return CGameUserSettings::Get().Input.bInvertGamepadLookY;
    }

    void GameUserSettings::SetInvertGamepadLookY(bool bInvert)
    {
        CGameUserSettings::Get().Input.bInvertGamepadLookY = bInvert;
    }

    bool GameUserSettings::GetRawMouseInput()
    {
        return CGameUserSettings::Get().Input.bRawMouseInput;
    }

    void GameUserSettings::SetRawMouseInput(bool bRaw)
    {
        CGameUserSettings::Get().Input.bRawMouseInput = bRaw;
    }

    bool GameUserSettings::IsActionToggled(const FName& Action)
    {
        return Algo::Contains(CGameUserSettings::Get().Input.ToggleActions, Action);
    }

    void GameUserSettings::SetActionToggled(const FName& Action, bool bToggled)
    {
        TVector<FName>& Toggles = CGameUserSettings::Get().Input.ToggleActions;
        Toggles.Remove(Action);
        if (bToggled && !Action.IsNone())
        {
            Toggles.Add(Action);
        }
    }

    EWindowMode GameUserSettings::GetWindowMode()
    {
        return CGameUserSettings::Get().WindowMode;
    }

    void GameUserSettings::SetWindowMode(EWindowMode Mode)
    {
        CGameUserSettings::Get().WindowMode = Mode;
    }

    FIntVector2 GameUserSettings::GetResolution()
    {
        const CGameUserSettings& Settings = CGameUserSettings::Get();
        return FIntVector2(Settings.ResolutionWidth, Settings.ResolutionHeight);
    }

    void GameUserSettings::SetResolution(FIntVector2 Resolution)
    {
        CGameUserSettings& Settings = CGameUserSettings::Get();
        Settings.ResolutionWidth = Math::Max(Resolution.x, 0);
        Settings.ResolutionHeight = Math::Max(Resolution.y, 0);
    }

    int32 GameUserSettings::GetRefreshRate()
    {
        return CGameUserSettings::Get().RefreshRate;
    }

    void GameUserSettings::SetRefreshRate(int32 RefreshRate)
    {
        CGameUserSettings::Get().RefreshRate = Math::Max(RefreshRate, 0);
    }

    int32 GameUserSettings::GetDisplayModeCount()
    {
        const FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
        return Window != nullptr ? Window->GetDisplayModes().Num() : 0;
    }

    SDisplayMode GameUserSettings::GetDisplayMode(int32 Index)
    {
        const FWindow* Window = Windowing::TryGetPrimaryWindowHandle();
        if (Window == nullptr)
        {
            return SDisplayMode{};
        }
        const TVector<SDisplayMode> Modes = Window->GetDisplayModes();
        return Index >= 0 && Index < Modes.Num() ? Modes[Index] : SDisplayMode{};
    }

    bool GameUserSettings::GetVSync()
    {
        return CGameUserSettings::Get().bVSync;
    }

    void GameUserSettings::SetVSync(bool bEnabled)
    {
        CGameUserSettings::Get().bVSync = bEnabled;
    }

    EHDROutput GameUserSettings::GetHDROutput()
    {
        return CGameUserSettings::Get().HDROutput;
    }

    void GameUserSettings::SetHDROutput(EHDROutput Mode)
    {
        CGameUserSettings::Get().HDROutput = Mode;
    }

    float GameUserSettings::GetHDRPaperWhiteNits()
    {
        return CGameUserSettings::Get().HDRPaperWhiteNits;
    }

    void GameUserSettings::SetHDRPaperWhiteNits(float Nits)
    {
        CGameUserSettings::Get().HDRPaperWhiteNits = Math::Max(Nits, 0.0f);
    }

    bool GameUserSettings::IsHDROutputActive()
    {
        const FRenderManager* Manager = TryRender();
        return Manager != nullptr && Manager->GetHDROutput().bActive;
    }

    int32 GameUserSettings::GetFrameRateLimit()
    {
        return CGameUserSettings::Get().FrameRateLimit;
    }

    void GameUserSettings::SetFrameRateLimit(int32 FramesPerSecond)
    {
        CGameUserSettings::Get().FrameRateLimit = Math::Max(FramesPerSecond, 0);
    }

    EQualityLevel GameUserSettings::GetQuality(EScalabilityGroup Group)
    {
        return CGameUserSettings::Get().GetQuality(Group);
    }

    void GameUserSettings::SetQuality(EScalabilityGroup Group, EQualityLevel Level)
    {
        CGameUserSettings::Get().SetQuality(Group, Level);
    }

    EQualityLevel GameUserSettings::GetOverallQuality()
    {
        return CGameUserSettings::Get().GetOverallQuality();
    }

    void GameUserSettings::SetOverallQuality(EQualityLevel Level)
    {
        CGameUserSettings::Get().SetOverallQuality(Level);
    }

    void GameUserSettings::ApplySettings()
    {
        CGameUserSettings::Get().Apply();
    }

    void GameUserSettings::SaveSettings()
    {
        CGameUserSettings::Get().Save();
    }

    bool GameUserSettings::GetOverrideAntiAliasing()
    {
        return CGameUserSettings::Get().bOverrideAntiAliasing;
    }

    void GameUserSettings::SetOverrideAntiAliasing(bool bOverride)
    {
        CGameUserSettings::Get().bOverrideAntiAliasing = bOverride;
    }

    EAntiAliasingMethod GameUserSettings::GetAntiAliasing()
    {
        return CGameUserSettings::Get().AntiAliasing;
    }

    void GameUserSettings::SetAntiAliasing(EAntiAliasingMethod Method)
    {
        CGameUserSettings& Settings = CGameUserSettings::Get();
        Settings.AntiAliasing = Method;
        Settings.bOverrideAntiAliasing = true;
    }

    ERenderResolution GameUserSettings::GetRenderResolution()
    {
        return CGameUserSettings::Get().RenderResolution;
    }

    void GameUserSettings::SetRenderResolution(ERenderResolution Resolution)
    {
        CGameUserSettings& Settings = CGameUserSettings::Get();
        Settings.RenderResolution = Resolution;
        Settings.bOverrideAntiAliasing = true;
    }

    float GameUserSettings::GetScreenPercentage()
    {
        return CGameUserSettings::Get().ScreenPercentage;
    }

    void GameUserSettings::SetScreenPercentage(float Percent)
    {
        CGameUserSettings& Settings = CGameUserSettings::Get();
        Settings.ScreenPercentage = Math::Clamp(Percent, 25.0f, 100.0f);
        Settings.bOverrideAntiAliasing = true;
    }

    void GameUserSettings::SetOverrideDynamicResolution(bool bOverride)
    {
        CGameUserSettings::Get().OverrideDynamicResolution(bOverride);
    }

    bool GameUserSettings::GetOverrideDynamicResolution()
    {
        return CGameUserSettings::Get().bOverrideDynamicResolution;
    }

    bool GameUserSettings::GetDynamicResolution()
    {
        return CGameUserSettings::Get().bDynamicResolution;
    }

    void GameUserSettings::SetDynamicResolution(bool bEnabled)
    {
        SetOverrideDynamicResolution(true);
        CGameUserSettings::Get().bDynamicResolution = bEnabled;
    }

    int32 GameUserSettings::GetDynamicResolutionFrameRate()
    {
        return CGameUserSettings::Get().DynamicResolutionFrameRate;
    }

    void GameUserSettings::SetDynamicResolutionFrameRate(int32 FrameRate)
    {
        SetOverrideDynamicResolution(true);
        CGameUserSettings::Get().DynamicResolutionFrameRate = Math::Clamp(FrameRate, 0, 1000);
    }

    float GameUserSettings::GetDynamicResolutionMinPercentage()
    {
        return CGameUserSettings::Get().DynamicResolutionMinPercentage;
    }

    void GameUserSettings::SetDynamicResolutionMinPercentage(float Percent)
    {
        SetOverrideDynamicResolution(true);
        CGameUserSettings::Get().DynamicResolutionMinPercentage = Math::Clamp(Percent, 25.0f, 100.0f);
    }

    float GameUserSettings::GetCurrentRenderPercentage()
    {
        const FRenderManager* Manager = TryRender();
        return Manager != nullptr ? Manager->GetDynamicResolution().GetDrawnScale() * 100.0f : 100.0f;
    }

    namespace
    {
        TVector<EAntiAliasingMethod> AvailableAntiAliasing()
        {
            TVector<IUpscaler*> Registered;
            FUpscalerRegistry::GetRegistered(Registered);

            // Built into every renderer rather than registered, so these are always on offer.
            TVector<EAntiAliasingMethod> Methods = { EAntiAliasingMethod::None, EAntiAliasingMethod::SMAA, EAntiAliasingMethod::SMAAT2x, EAntiAliasingMethod::TAA };
            for (IUpscaler* Upscaler : Registered)
            {
                if (Upscaler != nullptr && Upscaler->IsSupported())
                {
                    Methods.AddUnique(Upscaler->GetMethod());
                }
            }
            return Methods;
        }
    }

    int32 GameUserSettings::GetAvailableAntiAliasingCount()
    {
        return AvailableAntiAliasing().Num();
    }

    EAntiAliasingMethod GameUserSettings::GetAvailableAntiAliasing(int32 Index)
    {
        const TVector<EAntiAliasingMethod> Methods = AvailableAntiAliasing();
        return Index >= 0 && Index < Methods.Num() ? Methods[Index] : EAntiAliasingMethod::None;
    }

    void GameUserSettings::RevertSettings()
    {
        CGameUserSettings& Settings = CGameUserSettings::Get();
        Settings.Load();
        Settings.Apply();
    }

    void GameUserSettings::ResetToDefaults()
    {
        CGameUserSettings::Get().ResetToDefaults();
    }
}
