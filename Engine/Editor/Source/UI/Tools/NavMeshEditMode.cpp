#include "NavMeshEditMode.h"
#include "World/ECS/Registry.h"

#include "AI/Navigation/NavMesh.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "ViewModeMenu.h"
#include "World/Entity/Components/NavLinkComponent.h"
#include "World/Entity/Components/NavMeshComponent.h"
#include "World/Entity/Components/NavModifierComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/DebugDrawSystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        const FVector4 kVolumeColor(0.95f, 0.65f, 0.10f, 1.0f);
        const FVector4 kBakedColor (0.30f, 0.85f, 0.45f, 1.0f);
        const FVector4 kBakingColor(0.85f, 0.85f, 0.20f, 1.0f);
        const FVector4 kLinkColor  (1.00f, 0.30f, 0.95f, 1.0f);

        // Mirrors the nav debug palette so a modifier reads as the area it stamps.
        FVector4 ModifierColor(ENavArea Area)
        {
            switch (Area)
            {
                case ENavArea::Ground: return FVector4(0.20f, 0.85f, 0.30f, 1.0f);
                case ENavArea::Water:  return FVector4(0.20f, 0.45f, 0.95f, 1.0f);
                case ENavArea::Door:   return FVector4(0.95f, 0.65f, 0.15f, 1.0f);
                case ENavArea::Danger: return FVector4(0.95f, 0.20f, 0.20f, 1.0f);
                case ENavArea::Null:   return FVector4(0.85f, 0.25f, 0.25f, 1.0f);
                default:               return FVector4(0.75f, 0.30f, 0.95f, 1.0f);
            }
        }
    }

    void FNavigationEditMode::DrawOverlay(CWorld* World, ImVec2, ImVec2, const SCameraComponent&)
    {
        if (!World)
        {
            return;
        }

        auto View = World->View<SNavMeshComponent>();
        for (ECS::FEntity Entity : View)
        {
            const SNavMeshComponent& Nav = View.Get<SNavMeshComponent>(Entity);
            const bool bBaking = Nav.Runtime.State == ENavBakeState::Building || Nav.Runtime.State == ENavBakeState::Initializing;
            const FVector4 Color = bBaking ? kBakingColor : (Nav.HasBakedData() ? kBakedColor : kVolumeColor);
            // Duration -1 = single frame; the overlay re-emits each tick so the wireframe is always present.
            World->GetDebugInterface(ESceneOverlay::Editor)->DrawBox(Nav.Center, Nav.GetWorldExtents(), FQuat(1.0f, 0.0f, 0.0f, 0.0f), Color, 1.5f, true, -1.0f);
        }

        // Authoring aids, so a volume or link is visible while it is being placed rather than only after a bake.
        auto ModifierView = World->View<SNavModifierComponent, ECS::Read<STransformComponent>>();
        for (ECS::FEntity Entity : ModifierView)
        {
            const SNavModifierComponent& Modifier = ModifierView.Get<SNavModifierComponent>(Entity);
            if (!Modifier.bEnabled)
            {
                continue;
            }

            const FTransform WT = World->GetEntityTransform(Entity);
            const FVector3 Scale = WT.GetScale();
            const FVector3 Center = WT.TransformPosition(Modifier.Offset);
            const FVector3 Half(Modifier.Extents.x * Math::Abs(Scale.x), Modifier.Extents.y * Math::Abs(Scale.y), Modifier.Extents.z * Math::Abs(Scale.z));
            World->GetDebugInterface(ESceneOverlay::Editor)->DrawBox(Center, Half, WT.GetRotation(), ModifierColor(Modifier.Area), 1.5f, true, -1.0f);
        }

        auto LinkView = World->View<SNavLinkComponent, ECS::Read<STransformComponent>>();
        for (ECS::FEntity Entity : LinkView)
        {
            const SNavLinkComponent& Link = LinkView.Get<SNavLinkComponent>(Entity);
            if (!Link.bEnabled)
            {
                continue;
            }

            const FTransform LinkWorld = World->GetEntityTransform(Entity);
            const FVector3 Start = LinkWorld.TransformPosition(Link.Start);
            const FVector3 End   = LinkWorld.TransformPosition(Link.End);
            World->GetDebugInterface(ESceneOverlay::Editor)->DrawSphere(Start, Link.Radius, kLinkColor, 1.5f, true, -1.0f);
            World->GetDebugInterface(ESceneOverlay::Editor)->DrawSphere(End,   Link.Radius, kLinkColor, 1.5f, true, -1.0f);

            const FVector3 Delta = End - Start;
            const float Length = Math::Length(Delta);
            if (Length > Math::kSmallNumber)
            {
                World->GetDebugInterface(ESceneOverlay::Editor)->DrawArrow(Start, Delta / Length, Length, kLinkColor, 2.0f, true, -1.0f, 0.25f);
                if (!Link.bBidirectional)
                {
                    continue;
                }
                World->GetDebugInterface(ESceneOverlay::Editor)->DrawArrow(End, -Delta / Length, Length, kLinkColor, 2.0f, true, -1.0f, 0.25f);
            }
        }
    }

    void FNavigationEditMode::DrawToolbar(CWorld* World, float ButtonSize)
    {
        if (!World)
        {
            return;
        }

        ImGui::SameLine();
        ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
        ImGui::SameLine();

        SSceneViewSettings& MainView = World->GetRenderSettings().MainView;
        const bool bShow = EnumHasAnyFlags(MainView.Overlays | DebugDraw::GetForcedOverlays(), ESceneOverlay::Navigation);
        if (ImGui::Button(bShow ? LE_ICON_EYE : LE_ICON_EYE_OFF, ImVec2(ButtonSize, ButtonSize)))
        {
            ViewModeMenu::ToggleOverlay(MainView, ESceneOverlay::Navigation);
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(bShow ? "Hide the navmesh in the main view" : "Show the navmesh in the main view");
        }

        // Routine placement re-bakes automatically, so this is for when world geometry changed.
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_REFRESH, ImVec2(ButtonSize, ButtonSize)))
        {
            auto View = World->View<SNavMeshComponent>();
            for (ECS::FEntity Entity : View)
            {
                View.Get<SNavMeshComponent>(Entity).bBakeRequested = true;
            }
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Rebuild navigation");
        }

        // Compact state readout for the first nav volume.
        auto View = World->View<SNavMeshComponent>();
        for (ECS::FEntity Entity : View)
        {
            const SNavMeshComponent& Nav = View.Get<SNavMeshComponent>(Entity);
            const bool bBaking = Nav.Runtime.State == ENavBakeState::Building || Nav.Runtime.State == ENavBakeState::Initializing;
            ImGui::SameLine();
            if (bBaking)
            {
                ImGui::TextColored(ImVec4(kBakingColor.x, kBakingColor.y, kBakingColor.z, 1.0f), "Baking...");
            }
            else if (Nav.Runtime.State == ENavBakeState::Failed)
            {
                ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "bake failed");
            }
            else if (Nav.Runtime.Mesh && Nav.Runtime.Mesh->IsReady())
            {
                const FNavDebugStats Stats = Nav.Runtime.Mesh->GetDebugStats();
                if (Stats.OffMeshLinks > 0)
                {
                    ImGui::TextDisabled("%d tiles | %d tris | %d links", Stats.LoadedTiles, Stats.Triangles, Stats.OffMeshLinks);
                }
                else
                {
                    ImGui::TextDisabled("%d tiles | %d tris", Stats.LoadedTiles, Stats.Triangles);
                }
            }
            break;
        }
    }
}
