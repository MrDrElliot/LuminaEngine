#include "RuntimePCH.h"
#include "TerrainLandformComponent.h"
#include "Core/Reflection/PropertyChangedEvent.h"

namespace Lumina
{
    namespace
    {
        struct FTerrainLandformPresetValues
        {
            float Radius;
            float Height;
            float Sharpness;
            float Roundness;
            float TopSize;
            float CraterSize;
            float CraterDepth;
            float Irregularity;
            float Ruggedness;
            float FeatureSize;
            int32 Octaves;
            float Ridged;
            float Erosion;
            float Warp;
            int32 Terraces;
            float TerraceSharpness;
        };

        // Indexed by ETerrainLandformPreset past Custom.
        constexpr FTerrainLandformPresetValues kPresets[] =
        {
            { 220.0f, 150.0f, 1.5f, 0.3f, 0.0f,  0.0f,  0.0f, 0.30f, 0.70f,  90.0f, 6, 0.8f, 0.5f, 25.0f, 0, 0.6f },
            { 180.0f, 210.0f, 1.8f, 0.1f, 0.0f,  0.0f,  0.0f, 0.35f, 0.80f,  70.0f, 7, 1.0f, 0.7f, 30.0f, 0, 0.6f },
            { 120.0f,  28.0f, 1.0f, 1.0f, 0.0f,  0.0f,  0.0f, 0.20f, 0.15f,  60.0f, 4, 0.0f, 0.2f, 10.0f, 0, 0.6f },
            { 140.0f,  55.0f, 0.7f, 1.0f, 0.55f, 0.0f,  0.0f, 0.25f, 0.12f,  50.0f, 5, 0.3f, 0.3f, 15.0f, 4, 0.6f },
            { 240.0f, 150.0f, 1.8f, 0.2f, 0.08f, 0.14f, 0.3f, 0.10f, 0.25f,  60.0f, 6, 0.6f, 0.6f, 10.0f, 0, 0.6f },
            {  60.0f,   8.0f, 2.0f, 0.5f, 0.35f, 0.55f, 3.0f, 0.10f, 0.10f,  20.0f, 4, 0.5f, 0.2f,  4.0f, 0, 0.6f },
            { 150.0f, -25.0f, 1.0f, 1.0f, 0.3f,  0.0f,  0.0f, 0.25f, 0.10f,  60.0f, 4, 0.0f, 0.2f, 10.0f, 0, 0.6f },
            { 200.0f,  10.0f, 1.0f, 1.0f, 0.7f,  0.0f,  0.0f, 0.20f, 1.00f,  45.0f, 3, 0.9f, 0.0f, 20.0f, 0, 0.6f },
            { 180.0f,  55.0f, 1.0f, 0.6f, 0.2f,  0.0f,  0.0f, 0.30f, 0.60f,  60.0f, 6, 0.7f, 0.8f, 20.0f, 7, 0.5f },
        };
    }

    void STerrainLandformComponent::ApplyPreset()
    {
        if (Preset == ETerrainLandformPreset::Custom)
        {
            return;
        }
        const FTerrainLandformPresetValues& Values = kPresets[(int32)Preset - 1];
        Radius           = Values.Radius;
        Height           = Values.Height;
        Sharpness        = Values.Sharpness;
        Roundness        = Values.Roundness;
        TopSize          = Values.TopSize;
        CraterSize       = Values.CraterSize;
        CraterDepth      = Values.CraterDepth;
        Irregularity     = Values.Irregularity;
        Ruggedness       = Values.Ruggedness;
        FeatureSize      = Values.FeatureSize;
        Octaves          = Values.Octaves;
        Ridged           = Values.Ridged;
        Erosion          = Values.Erosion;
        Warp             = Values.Warp;
        Terraces         = Values.Terraces;
        TerraceSharpness = Values.TerraceSharpness;
    }

    #if USING(WITH_EDITOR)
    void STerrainLandformComponent::PostEditChange(const FPropertyChangedEvent& Event)
    {
        if (Event.PropertyName == FName("Preset"))
        {
            ApplyPreset();
        }
    }
    #endif
}
