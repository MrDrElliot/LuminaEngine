#pragma once

#define USE_IMGUI_API
#include <imgui.h>
#include "ImGuizmo.h"
#include "EditorAction.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Transactions/ObjectSnapshotCommand.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    class CWorld;
    class CStruct;
    struct SCameraComponent;

    // The host's gizmo choices, so a mode's own gizmo follows the same keys and snapping.
    struct FModeGizmoSettings
    {
        ImGuizmo::OPERATION Operation = ImGuizmo::TRANSLATE;
        ImGuizmo::MODE      Space     = ImGuizmo::WORLD;
        bool  bSnap          = false;
        float SnapTranslate  = 0.1f;
        float SnapRotate     = 5.0f;
        float SnapScale      = 0.1f;
    };

    // What a mode may ask of its host, so it can wrap an interaction in undo without knowing the tool.
    class IEditorModeContext
    {
    public:

        virtual ~IEditorModeContext() = default;

        virtual void BeginModeTransaction() = 0;
        virtual void EndModeTransaction(const char* Name) = 0;

        // Cheaper, for an interaction that only adds entities; EndModeTransaction closes it.
        virtual void BeginModeCreationTransaction() = 0;

        // For an object outside the world, such as an asset the mode edits; EndModeTransaction closes it.
        virtual void BeginModeObjectTransaction(CObject* Object, const FObjectSnapshotCommand::FSerializer& Serializer) = 0;

        // One step snapshotting Object around Edit, or part of the step already open.
        virtual void RunModeObjectTransaction(const char* Name, CObject* Object, const FObjectSnapshotCommand::FSerializer& Serializer, const TFunction<void()>& Edit) = 0;

        // Joins the open transaction, for state the world snapshot does not hold, such as a terrain's tiles.
        virtual void RecordModeCommand(TUniquePtr<IUndoableCommand> Command) = 0;

        // Snapshots only that component on those entities; EndModeTransaction closes it.
        virtual void BeginModeComponentTransaction(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType) = 0;

        // Drops the open step without recording it, for a canceled preview the mode has already put back.
        virtual void AbortModeTransaction() = 0;

        virtual FModeGizmoSettings GetModeGizmoSettings() const = 0;

        // Tells the camera a mode gizmo is under the cursor, so Alt and drag does not orbit away from it.
        virtual void SetModeGizmoHovered(bool bHovered) = 0;

        virtual ECS::FEntity GetModeSelectionFocus() const = 0;
        virtual void SetModeSelection(ECS::FEntity Entity) = 0;
    };

    // One exclusive viewport input mode; the host routes tick, overlay and toolbar to the active one.
    class IWorldEditorMode
    {
    public:

        virtual ~IWorldEditorMode() = default;

        virtual const char* GetDisplayName() const = 0;
        virtual const char* GetIcon() const { return LE_ICON_CURSOR_DEFAULT; }
        virtual const char* GetTooltip() const { return nullptr; }
        virtual void OnEnter(CWorld* World) {}
        virtual void OnExit(CWorld* World) {}
        virtual void Tick(CWorld* World, const SCameraComponent& Camera, bool bViewportHovered, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize) {}
        virtual void DrawOverlay(CWorld* World, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera) {}
        virtual void DrawToolbar(CWorld* World, float ButtonSize) {}

        // True when the mode owns viewport input outright, so the host drops its own selection, marquee and gizmo.
        virtual bool ConsumesViewportInput() const { return true; }

        // Raised on every mode after an undo or redo, active or not.
        virtual void OnPostUndoRedo(CWorld* World) {}

        // Keys that win over the editor's own while the viewport is hovered in this mode.
        virtual const TVector<FEditorAction>* GetActions() const { return nullptr; }

        void SetContext(IEditorModeContext* InContext) { Context = InContext; }

    protected:

        template<typename TEdit>
        void RunModeTransaction(const char* Name, TEdit&& Edit)
        {
            if (Context)
            {
                Context->BeginModeTransaction();
            }
            Edit();
            if (Context)
            {
                Context->EndModeTransaction(Name);
            }
        }

        IEditorModeContext* Context = nullptr;
    };

    // The registry's stable first entry, whose picking, marquee and gizmo the world editor handles itself.
    class FSelectionEditorMode final : public IWorldEditorMode
    {
    public:

        const char* GetDisplayName() const override { return "Select"; }
        const char* GetIcon() const override { return LE_ICON_CURSOR_DEFAULT; }
        const char* GetTooltip() const override { return "Click to pick entities; drag to marquee-select; use the transform gizmo."; }
        bool ConsumesViewportInput() const override { return false; }
    };
}
