#include "ViewModeMenu.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "World/World.h"
#include "World/Entity/Systems/DebugDrawSystem.h"
#include <imgui_internal.h>

namespace Lumina::ViewModeMenu
{
    namespace
    {
        struct FModeEntry
        {
            const char*     Group;
            const char*     Label;
            ESceneViewMode  Mode;
        };

        constexpr FModeEntry kModes[] =
        {
            { "Shading",        "Lit",                  ESceneViewMode::Lit },
            { "Shading",        "Unlit",                ESceneViewMode::Unlit },

            { "Buffers",        "Base Color",           ESceneViewMode::BaseColor },
            { "Buffers",        "World Normal",         ESceneViewMode::WorldNormal },
            { "Buffers",        "Shading Normal",       ESceneViewMode::ShadingNormal },
            { "Buffers",        "Roughness",            ESceneViewMode::Roughness },
            { "Buffers",        "Metallic",             ESceneViewMode::Metallic },
            { "Buffers",        "Ambient Occlusion",    ESceneViewMode::AmbientOcclusion },
            { "Buffers",        "Emissive",             ESceneViewMode::Emissive },
            { "Buffers",        "Specular",             ESceneViewMode::Specular },
            { "Buffers",        "Self Shadow",          ESceneViewMode::SelfShadow },
            { "Buffers",        "UV",                   ESceneViewMode::UV },
            { "Buffers",        "Velocity",             ESceneViewMode::Velocity },

            // Clearcoat borrows SelfShadow and Specular, so each view marks pixels with no stored value.
            { "Shading Models", "Shading Model",        ESceneViewMode::ShadingModel },
            { "Shading Models", "Clearcoat",            ESceneViewMode::Clearcoat },
            { "Shading Models", "Clearcoat Roughness",  ESceneViewMode::ClearcoatRoughness },

            { "Geometry",       "Meshlets",             ESceneViewMode::Meshlets },
            { "Geometry",       "Material ID",          ESceneViewMode::MaterialID },
            { "Geometry",       "Triangle ID",          ESceneViewMode::TriangleID },
            // Deferred opaque only, since the wire comes from the VisBuffer triangle terrain never enters.
            { "Geometry",       "Wireframe Overlay",    ESceneViewMode::WireframeOverlay },
            // Green is one triangle per 2x2 quad, red is one live lane in four.
            { "Geometry",       "Quad Efficiency",      ESceneViewMode::QuadEfficiency },

            { "Lighting",       "Light Complexity",     ESceneViewMode::LightComplexity },
            { "Lighting",       "Light Clusters",       ESceneViewMode::ClusterGrid },
            { "Lighting",       "Shadow Levels",        ESceneViewMode::ShadowLevels },
            { "Lighting",       "Sun Far Shadow",       ESceneViewMode::SunFarShadow },
            // Redraws every cached page while open, so each caster shows how it rasterizes rather than only the ones that moved.
            { "Lighting",       "Shadow Raster",        ESceneViewMode::ShadowRaster },
            // Turns its overlay on with it, which names the objects and says what each color means.
            { "Lighting",       "Shadow Page Redraws",  ESceneViewMode::ShadowRedraws },
            { "Lighting",       "GTAO",                 ESceneViewMode::GTAO },
            { "Lighting",       "Bent Normal",          ESceneViewMode::BentNormal },
            { "Lighting",       "Distance Field AO",    ESceneViewMode::DistanceFieldAO },
            { "Lighting",       "World Distance Field", ESceneViewMode::WorldDistanceField },
            { "Lighting",       "Screen Space GI",      ESceneViewMode::ScreenSpaceGI },
            // The two failure modes look identical in a lit view, hence two separate inspectors.
            { "Lighting",       "Probe Influence",      ESceneViewMode::ProbeInfluence },
            { "Lighting",       "Probe Radiance",       ESceneViewMode::ProbeRadiance },

            // Raw OIT target inspectors, for chasing translucency artifacts.
            { "Translucency",   "OIT Accum Color",      ESceneViewMode::OITAccumColor },
            { "Translucency",   "OIT Transmittance",    ESceneViewMode::OITTransmittance },
            { "Translucency",   "OIT Layer Count",      ESceneViewMode::OITLayerCount },
        };

        constexpr FOverlayEntry kOverlays[] =
        {
            { ESceneOverlay::World,           "Game Debug Draw",         "What scripts and systems draw through World.Debug." },
            { ESceneOverlay::Collision,       "Collision",               "Physics shapes and contacts." },
            { ESceneOverlay::Navigation,      "Navigation",              "The navmesh, its links and the paths over it.", "P" },
            { ESceneOverlay::Skeletons,       "Skeletons",               "The bones of every skeletal mesh." },
            { ESceneOverlay::ShadowRedraws,   "Shadow Page Redraws",     "The objects that made the sun's cached shadow pages draw again, and how many pages each cause cost." },
            { ESceneOverlay::LagCompensation, "Lag Compensation Hitboxes", "The host's recorded hitboxes, now and at the far edge of the rewind window.", nullptr, true },
            { ESceneOverlay::Proxies,         "Proxy Interpolation",     "Each remote entity's newest received pose against where it is drawn.", nullptr, true },
            { ESceneOverlay::NetStats,        "Network Stats",           "Connection, traffic and clock figures.", nullptr, true },
            { ESceneOverlay::Interest,        "Interest Management",     "The relevancy grid and what each client holds.", nullptr, true },
            { ESceneOverlay::Simulation,      "Deterministic Simulation", "Ticks, rollbacks and checksums, with the simulated entities marked.", nullptr, true },
        };

        void Tooltip(const char* Text)
        {
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s", Text);
            }
        }

        bool DrawModes(SSceneViewSettings& Settings, bool bMainView)
        {
            bool bChanged = false;
            const char* Group = nullptr;
            for (const FModeEntry& Entry : kModes)
            {
                if (Group == nullptr || strcmp(Group, Entry.Group) != 0)
                {
                    if (Group != nullptr)
                    {
                        ImGui::Spacing();
                    }
                    Group = Entry.Group;
                    ImGui::TextDisabled("%s", Group);
                    ImGui::Separator();
                }

                const bool bAvailable = bMainView || !IsMainViewOnly(Entry.Mode);
                if (ImGui::MenuItem(Entry.Label, nullptr, Settings.Mode == Entry.Mode, bAvailable))
                {
                    Settings.Mode = Entry.Mode;
                    bChanged = true;
                }
                if (!bAvailable)
                {
                    Tooltip("Only the main view can show this, because it is traced from that camera.");
                }
            }
            return bChanged;
        }

        bool DrawOverlays(SSceneViewSettings& Settings, CWorld* World)
        {
            bool bChanged = false;
            bool bInNetworking = false;
            const ESceneOverlay Forced = DebugDraw::GetForcedOverlays();

            // Several go on together, so the menu stays open between them.
            ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
            for (const FOverlayEntry& Entry : kOverlays)
            {
                if (Entry.bNetworking && !bInNetworking)
                {
                    bInNetworking = true;
                    ImGui::SeparatorText("Networking");
                }

                const bool bAvailable = Entry.Overlay != ESceneOverlay::Collision || (World != nullptr && World->GetPhysicsScene() != nullptr);
                if (ImGui::MenuItem(Entry.Label, Entry.Shortcut, EnumHasAnyFlags(Settings.Overlays | Forced, Entry.Overlay), bAvailable))
                {
                    ToggleOverlay(Settings, Entry.Overlay);
                    bChanged = true;
                }
                Tooltip(bAvailable ? Entry.Tooltip : "This world has no physics until it plays.");
            }
            ImGui::PopItemFlag();
            return bChanged;
        }
    }

    const char* GetModeLabel(ESceneViewMode Mode)
    {
        const auto Found = Algo::FindIf(kModes, [Mode](const FModeEntry& Entry) { return Entry.Mode == Mode; });
        return Found != std::end(kModes) ? Found->Label : "Unknown";
    }

    TSpan<const FOverlayEntry> GetOverlays()
    {
        return TSpan<const FOverlayEntry>(kOverlays, std::size(kOverlays));
    }

    void ToggleOverlay(SSceneViewSettings& Settings, ESceneOverlay Overlay)
    {
        const bool bForced = EnumHasAnyFlags(DebugDraw::GetForcedOverlays(), Overlay);
        if (bForced)
        {
            DebugDraw::StopForcingOverlays(Overlay);
        }
        Settings.SetOverlay(Overlay, !bForced && !Settings.Shows(Overlay));
    }

    bool Draw(SSceneViewSettings& Settings, CWorld* World, const FViewTraits& Traits)
    {
        bool bChanged = false;

        // The part after the marks is the menu's identity, so picking a mode does not close it.
        if (ImGui::BeginMenu(*FormatAs<FFixedString>("View Mode ({})###ViewMode", GetModeLabel(Settings.Mode))))
        {
            bChanged |= DrawModes(Settings, Traits.bMainView);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Overlays"))
        {
            bChanged |= DrawOverlays(Settings, World);
            ImGui::EndMenu();
        }

        bChanged |= ImGui::MenuItem("Wireframe", nullptr, &Settings.bWireframe);

        if (Traits.bOffersGameView)
        {
            const bool bGameView = !Settings.Shows(ESceneOverlay::Editor);
            if (ImGui::MenuItem("Game View", "G", bGameView))
            {
                Settings.SetOverlay(ESceneOverlay::Editor, bGameView);
                bChanged = true;
            }
            Tooltip("Hides the grid, icons, gizmos and other editor marks.");
        }
        return bChanged;
    }
}
