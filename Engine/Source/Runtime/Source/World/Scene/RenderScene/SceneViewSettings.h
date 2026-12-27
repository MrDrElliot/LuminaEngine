#pragma once

#include <bit>
#include "Core/Object/ObjectMacros.h"
#include "SceneViewSettings.generated.h"

namespace Lumina
{
    // What a view shows in place of the lit scene, with values that match DEBUG_MODE_* in Common.slang.
    REFLECT()
    enum class ESceneViewMode : uint8
    {
        Lit                 = 0,
        Unlit               = 1,
        Meshlets            = 2,
        WorldNormal         = 3,
        ShadingNormal       = 4,
        BaseColor           = 5,
        Roughness           = 6,
        Metallic            = 7,
        AmbientOcclusion    = 8,
        Emissive            = 9,
        UV                  = 10,
        LightComplexity     = 11,
        ClusterGrid         = 12,
        ShadowLevels        = 13,
        SunFarShadow        = 14,
        GTAO                = 15,
        MaterialID          = 16,
        TriangleID          = 17,
        OITAccumColor       = 18,
        OITTransmittance    = 20,
        OITLayerCount       = 21,
        ProbeInfluence      = 22,
        ProbeRadiance       = 23,
        Specular            = 24,
        ShadingModel        = 25,
        Clearcoat           = 26,
        ClearcoatRoughness  = 27,
        SelfShadow          = 28,
        WireframeOverlay    = 29,
        Velocity            = 30,
        QuadEfficiency      = 31,
        ScreenSpaceGI       = 32,
        ShadowRaster        = 33,
        BentNormal          = 34,
        DistanceFieldAO     = 35,
        WorldDistanceField  = 36,
        ShadowRedraws       = 37,
    };

    // Debug drawing laid over a view, where every bit is a channel its producers draw into.
    REFLECT(BitMask)
    enum class ESceneOverlay : uint16
    {
        None            = 0,
        // What the game and its systems draw through World.Debug.
        World           = BIT(0),
        // The grid, icons, selection outline and editor marks.
        Editor          = BIT(1),
        Collision       = BIT(2),
        Navigation      = BIT(3),
        Skeletons       = BIT(4),
        // The host's recorded hitboxes, now and at the far edge of the rewind window.
        LagCompensation = BIT(5),
        // Each remote entity's newest received pose against where it is drawn.
        Proxies         = BIT(6),
        // Connection, traffic and clock figures as screen text.
        NetStats        = BIT(7),
        // The host's relevancy grid, each client's interest radii, and what each client holds by detail tier.
        Interest        = BIT(8),
        // The deterministic simulation's ticks, rollbacks and checksums, with its entities marked.
        Simulation      = BIT(9),
        // The objects that made the sun's shadow pages draw again, and how many pages each cause cost.
        ShadowRedraws   = BIT(10),
    };

    ENUM_CLASS_FLAGS(ESceneOverlay);

    inline constexpr int32 kNumSceneOverlays = 11;

    constexpr int32 SceneOverlayIndex(ESceneOverlay Overlay) { return std::countr_zero((uint16)Overlay); }

    // Traced from the main camera alone, so any other view shows the lit scene instead.
    constexpr bool IsMainViewOnly(ESceneViewMode Mode)
    {
        switch (Mode)
        {
        case ESceneViewMode::GTAO:
        case ESceneViewMode::BentNormal:
        case ESceneViewMode::DistanceFieldAO:
        case ESceneViewMode::ScreenSpaceGI:
        case ESceneViewMode::SunFarShadow:
        case ESceneViewMode::Velocity:
            return true;
        default:
            return false;
        }
    }

    // How one view shows the world, which each view owns so two of them can inspect different things.
    REFLECT()
    struct RUNTIME_API SSceneViewSettings
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        ESceneViewMode Mode = ESceneViewMode::Lit;

        PROPERTY(Editable)
        bool bWireframe = false;

        PROPERTY(Editable)
        ESceneOverlay Overlays = ESceneOverlay::World | ESceneOverlay::Editor;

        NODISCARD bool Shows(ESceneOverlay Overlay) const { return EnumHasAnyFlags(Overlays, Overlay); }

        void SetOverlay(ESceneOverlay Overlay, bool bShown) { Overlays = bShown ? (Overlays | Overlay) : (Overlays & ~Overlay); }

        // The scene as it is, with nothing drawn over it.
        NODISCARD static SSceneViewSettings Plain()
        {
            SSceneViewSettings Settings;
            Settings.Overlays = ESceneOverlay::None;
            return Settings;
        }
    };
}
