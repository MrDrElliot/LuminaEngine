#include "RuntimePCH.h"
#include "WeatherSystem.h"

#include "World/Entity/Components/WeatherComponent.h"
#include "World/Entity/Components/EntityTags.h"

namespace Lumina
{
    namespace WeatherSystemInternal
    {
        constexpr float kMaxStepSeconds = 0.25f;
        constexpr float kSnowingThreshold = 0.01f;

        // Smooth, aperiodic swing in [-1, 1] from three detuned sines.
        float GustNoise(double T)
        {
            constexpr double TwoPi = 6.283185307179586;
            const double N = 0.6 * Math::Sin(TwoPi * T) + 0.3 * Math::Sin(TwoPi * 2.71 * T + 1.3) + 0.1 * Math::Sin(TwoPi * 6.13 * T + 0.4);
            return (float)N;
        }
    }

    void CWeatherSystem::Configure()
    {
        QueuesNoCommands();

        RequireUpdate(EUpdateStage::FrameEnd);
        RequireUpdate(EUpdateStage::Paused);
    }

    void CWeatherSystem::OnUpdate(const SSystemContext& Context)
    {
        using namespace WeatherSystemInternal;

        SWeatherState* State = &WeatherState.Get();

        const SWeatherComponent* Weather = nullptr;
        Weathers.ForEach([&Weather](const SWeatherComponent& Component)
        {
            if (Weather == nullptr && Component.bEnabled)
            {
                Weather = &Component;
            }
        });

        if (Weather == nullptr)
        {
            State->bActive = false;
            bHasActivePreset = false;
            return;
        }

        const float DeltaTime = Math::Min(Context.GetRealDeltaTime(), kMaxStepSeconds);

        const CWeatherPreset* Preset = Weather->Preset.Get();
        if (Preset != nullptr && Preset->HasAnyFlag(OF_NeedsLoad))
        {
            return;
        }

        FWeatherParams Target = Preset != nullptr ? Preset->Resolve() : FWeatherParams();
        Target.Rain.Intensity *= Weather->Intensity;
        Target.Snow.Intensity *= Weather->Intensity;
        Target.Wind.Speed     *= Math::Max(Weather->WindScale, 0.0f);
        if (!Weather->bControlEnvironment)
        {
            Target.Environment.Weight = 0.0f;
        }

        if (!bHasActivePreset || !State->bActive)
        {
            TransitionAlpha = 1.0f;
        }
        else if (Preset != ActivePreset)
        {
            TransitionFrom  = State->Params;
            TransitionAlpha = 0.0f;
        }
        ActivePreset     = Preset;
        bHasActivePreset = true;

        TransitionAlpha = Weather->TransitionTime > 0.0f ? Math::Min(TransitionAlpha + DeltaTime / Weather->TransitionTime, 1.0f) : 1.0f;
        const float Blend = Math::SmoothStep(0.0f, 1.0f, TransitionAlpha);

        State->Params  = TransitionAlpha >= 1.0f ? Target : FWeatherParams::Lerp(TransitionFrom, Target, Blend);
        if (TransitionAlpha < 1.0f)
        {
            // Each environment step rebakes the sky lighting, so the blend moves in a few dozen steps rather than every frame.
            constexpr float kEnvironmentBlendSteps = 32.0f;
            const float Stepped = std::round(Blend * kEnvironmentBlendSteps) / kEnvironmentBlendSteps;
            State->Params.Environment = FEnvironmentWeatherParams::Lerp(TransitionFrom.Environment, Target.Environment, Stepped);
        }
        State->bActive = true;

        const FWindParams& Wind = State->Params.Wind;
        GustTime += DeltaTime * Wind.GustFrequency;
        const float Gust      = GustNoise(GustTime);
        const float GustSpeed = Math::Max(Wind.Speed * (1.0f + Wind.Gustiness * Gust), 0.0f);
        const float Veer      = Wind.Gustiness * 0.3f * GustNoise(GustTime * 0.37 + 11.0);
        const FVector2 Direction(Wind.Direction.x * Math::Cos(Veer) - Wind.Direction.y * Math::Sin(Veer),
                                 Wind.Direction.x * Math::Sin(Veer) + Wind.Direction.y * Math::Cos(Veer));
        State->Wind = Direction * GustSpeed;
        State->GustTime = GustTime;
        State->CloudWindOffset += State->Wind * (Wind.CloudSpeedScale * DeltaTime);
        State->Time         += DeltaTime;
        State->FallDistance += (double)State->Params.Rain.FallSpeed * DeltaTime;
        State->RainWindX    += (double)State->Wind.x * DeltaTime;
        State->RainWindZ    += (double)State->Wind.y * DeltaTime;
        State->SnowFallDistance += (double)State->Params.Snow.FallSpeed * DeltaTime;

        const FSnowParams& Snow = State->Params.Snow;
        if (Weather->bOverrideSnowCover)
        {
            State->SnowCover = Weather->SnowCover;
        }
        else if (Snow.Intensity > kSnowingThreshold)
        {
            State->SnowCover = Math::MoveTowards(State->SnowCover, Snow.MaxCover, Snow.AccumulationRate * Snow.Intensity * DeltaTime);
        }
        else
        {
            State->SnowCover = Math::MoveTowards(State->SnowCover, 0.0f, Snow.MeltRate * DeltaTime);
        }

        const FRainParams& Rain = State->Params.Rain;
        if (Weather->bOverrideWetness)
        {
            State->Wetness     = Weather->Wetness;
            State->PuddleLevel = Weather->Wetness;
            return;
        }

        constexpr float kRainingThreshold = 0.01f;
        constexpr float kPuddleFillShare  = 0.35f;
        constexpr float kPuddleDrainShare = 0.5f;
        if (Rain.Intensity > kRainingThreshold)
        {
            const float Soak = Rain.WettingRate * Rain.Intensity * DeltaTime;
            State->Wetness     = Math::MoveTowards(State->Wetness, Rain.MaxWetness, Soak);
            State->PuddleLevel = Math::MoveTowards(State->PuddleLevel, Rain.MaxWetness * Rain.Intensity, Soak * kPuddleFillShare);
        }
        else
        {
            State->Wetness     = Math::MoveTowards(State->Wetness, 0.0f, Rain.DryingRate * DeltaTime);
            State->PuddleLevel = Math::MoveTowards(State->PuddleLevel, 0.0f, Rain.DryingRate * kPuddleDrainShare * DeltaTime);
        }
    }
}
