#include "RuntimePCH.h"
#include "TerrainSplineComponent.h"
#include "Core/Reflection/PropertyChangedEvent.h"

namespace Lumina
{
    namespace
    {
        struct FTerrainSplinePresetValues
        {
            ETerrainSplineHeight  HeightMode;
            float                 Width;
            float                 Falloff;
            ETerrainSplineFalloff FalloffShape;
            float                 HeightOffset;
            float                 ChannelDepth;
            bool                  bDownhillOnly;
            float                 EdgeNoise;
            float                 EdgeNoiseScale;
        };

        // Indexed by ETerrainSplinePreset past Custom.
        constexpr FTerrainSplinePresetValues kSplinePresets[] =
        {
            { ETerrainSplineHeight::Level,  8.0f,   6.0f, ETerrainSplineFalloff::Smooth,  0.0f, -0.15f, false, 0.0f, 12.0f },
            { ETerrainSplineHeight::Level,  2.0f,   2.5f, ETerrainSplineFalloff::Smooth,  0.0f,  0.1f,  false, 0.6f,  6.0f },
            { ETerrainSplineHeight::Cut,   14.0f,  22.0f, ETerrainSplineFalloff::Smooth, -1.0f,  2.5f,  true,  5.0f, 24.0f },
            { ETerrainSplineHeight::Cut,    3.0f,   6.0f, ETerrainSplineFalloff::Smooth, -0.3f,  0.6f,  true,  1.5f,  8.0f },
            { ETerrainSplineHeight::Offset, 3.0f,   2.0f, ETerrainSplineFalloff::Linear, -2.0f,  0.0f,  false, 0.0f, 12.0f },
            { ETerrainSplineHeight::Fill,   6.0f,  10.0f, ETerrainSplineFalloff::Linear,  0.0f,  0.0f,  false, 0.0f, 12.0f },
            { ETerrainSplineHeight::Offset, 2.0f,  45.0f, ETerrainSplineFalloff::Smooth, 14.0f,  0.0f,  false, 10.0f, 40.0f },
        };
    }

    void STerrainSplineComponent::ApplyPreset()
    {
        if (Preset == ETerrainSplinePreset::Custom)
        {
            return;
        }
        const FTerrainSplinePresetValues& Values = kSplinePresets[(int32)Preset - 1];
        HeightMode     = Values.HeightMode;
        Width          = Values.Width;
        Falloff        = Values.Falloff;
        FalloffShape   = Values.FalloffShape;
        HeightOffset   = Values.HeightOffset;
        ChannelDepth   = Values.ChannelDepth;
        bDownhillOnly  = Values.bDownhillOnly;
        EdgeNoise      = Values.EdgeNoise;
        EdgeNoiseScale = Values.EdgeNoiseScale;
    }

    #if USING(WITH_EDITOR)
    void STerrainSplineComponent::PostEditChange(const FPropertyChangedEvent& Event)
    {
        if (Event.PropertyName == FName("Preset"))
        {
            ApplyPreset();
        }
    }
    #endif
}
