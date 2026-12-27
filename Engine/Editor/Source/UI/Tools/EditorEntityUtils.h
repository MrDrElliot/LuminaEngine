#pragma once

#include "World/ECS/Registry.h"


#define USE_IMGUI_API
#include <imgui.h>
#include "Containers/String.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    class CWorld;
    struct FTreeNodeDisplay;
    struct SNameComponent;
    struct STransformComponent;
}

// Helpers shared by FWorldEditorTool and FPrefabEditorTool so the two agree by construction.
namespace Lumina::EditorEntityUtils
{
    /** True for tags/components that are tool-internal bookkeeping and must NOT be
     *  duplicated when copying an entity, nor serialized into a prefab. */
    bool IsEditorOnlyComponent(const ECS::FComponentTypeInfo& Type);
    bool IsEditorOnlyComponent(uint32 TypeHash);

    /** Standard filter for CWorld::DuplicateEntity, drops the editor-only set above
     *  so duplicates don't carry the source's selection / clipboard / dirty flags. */
    EDITOR_API bool DefaultDuplicateFilter(const ECS::FComponentTypeInfo& Type);

    // A child of a placed prefab is edited in that prefab and a streamed entity in its level, so neither is moved, copied or deleted here.
    EDITOR_API bool IsLockedEntity(const ECS::FRegistry& Registry, ECS::FEntity Entity);

    // Drops each entity with an ancestor also in Entities, since duplicating or saving that ancestor already carries it.
    TVector<ECS::FEntity> GatherHierarchyRoots(const ECS::FHierarchy& Hierarchy, TSpan<const ECS::FEntity> Entities);

    /** Relabels a renamed entity's outliner row, keeping its type icon and rebuilding its tooltip on next hover. */
    void RenameOutlinerRow(FTreeNodeDisplay& Display, FStringView NewName);

    /** Returns world-space center + radius covering Entity and descendants (mesh AABBs/
     *  transforms); false if nothing focusable. */
    bool ComputeFocusBoundsForEntity(ECS::FRegistry& Registry, ECS::FEntity Entity, FVector3& OutCenter, float& OutRadius);

    /** Single source of truth for selection/hover boxes: AABB+20% for meshes, else a unit box
     *  scaled by the transform. Returns false if the entity has no transform. */
    bool GetEntityDrawBox(ECS::FRegistry& Registry, ECS::FEntity Entity, FVector3& OutCenter, FVector3& OutHalfExtents, FQuat& OutRotation);

    /** Hover-style wireframe bounds box around any entity (via GetEntityDrawBox). No-op if unbounded. */
    void DrawEntityBounds(CWorld* World, ECS::FEntity Entity, const FVector4& Color, float Thickness = 3.0f, bool bDepthTest = true);

    /** Selection-style corner-bracket box around any entity (via GetEntityDrawBox). No-op if unbounded. */
    void DrawEntitySelectionBox(CWorld* World, ECS::FEntity Entity, const FVector4& Color, float CornerFraction = 0.2f, float Thickness = 5.0f, bool bDepthTest = true);
}
