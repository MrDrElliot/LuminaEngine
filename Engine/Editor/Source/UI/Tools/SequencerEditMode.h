#pragma once

#include "Assets/AssetTypes/Sequence/Sequence.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Memory/SmartPtr.h"
#include "UI/Properties/PropertyKeyer.h"
#include "UI/Tools/WorldEditorMode.h"

namespace Lumina
{
    class FPropertyTable;

    // Authors a cutscene against the editor world, keyed by posing entities with the ordinary gizmo, so it leaves viewport input alone.
    class EDITOR_API FSequencerEditMode final : public IWorldEditorMode, public IPropertyKeyer
    {
    public:

        FSequencerEditMode();
        ~FSequencerEditMode() override;

        const char* GetDisplayName() const override { return "Sequencer"; }
        const char* GetIcon() const override { return LE_ICON_FILMSTRIP; }
        const char* GetTooltip() const override { return "Author cutscenes: bind entities, key their transforms, and cut between cameras."; }
        bool ConsumesViewportInput() const override { return false; }

        void OnEnter(CWorld* World) override;
        void OnExit(CWorld* World) override;
        void Tick(CWorld* World, const SCameraComponent& Camera, bool bViewportHovered, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize) override;
        void DrawToolbar(CWorld* World, float ButtonSize) override;
        void DrawOverlay(CWorld* World, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera) override;
        void OnPostUndoRedo(CWorld* World) override;
        IPropertyKeyer* GetPropertyKeyer(const CWorld* World) override;

        NODISCARD EPropertyKeyState GetKeyState(CWorld* World, ECS::FEntity Entity, const CStruct* Component, FStringView Path) const override;
        void ToggleKey(CWorld* World, ECS::FEntity Entity, const CStruct* Component, FStringView Path) override;

        void SetSequence(CWorld* World, CSequence* NewSequence);
        void Seek(CWorld* World, float Time) { EvaluateAt(World, Time, true); }

        // Tracks are separate objects holding the keys, so every undo step images them along with the sequence.
        static void SerializeForUndo(FArchive& Ar, CObject* Object);

    private:

        struct FAutoKeyPose
        {
            ECS::FEntity    Entity = ECS::NullEntity;
            FVector3        Location;
            FVector3        Rotation;
            FVector3        Scale = FVector3(1.0f);
        };

        void BindToWorld(CWorld* World);
        void ReleaseBindings(CWorld* World);
        void EvaluateAt(CWorld* World, float NewTime, bool bJumped);
        void MarkSequenceDirty();
        void CommitEdit(CWorld* World);
        void ResetSelection();

        template<typename TEdit>
        void EditSequence(const char* Name, TEdit&& Edit)
        {
            if (Context != nullptr)
            {
                Context->RunModeObjectTransaction(Name, Sequence.Get(), &SerializeForUndo, Edit);
                return;
            }
            Edit();
        }

        // A drag or a typed field is one step, opened on its first change and closed once no item is active.
        void BeginDragEdit(const char* Name);
        void EndDragEdit();

        void RefreshAutoKeyWatch(CWorld* World);
        NODISCARD bool HasMovedSinceEvaluated(CWorld* World, int32 BindingIndex) const;
        void ProcessAutoKey(CWorld* World);

        void DrawSequencerWindow(CWorld* World);
        void DrawTransportBar(CWorld* World);
        void DrawBindingList(CWorld* World);
        void DrawAddTrackMenu(CWorld* World);
        void DrawTimeline(CWorld* World);
        void DrawTimeRuler(ImDrawList* DrawList, const ImVec2& Origin);
        void DrawCameraCutRow(CWorld* World, ImDrawList* DrawList, float RowY, bool bTimelineHovered);
        void DrawBindingRow(ImDrawList* DrawList, int32 BindingIndex, int32 RowIndex, float RowY, bool bTimelineHovered);
        void DrawTrackRow(ImDrawList* DrawList, int32 TrackIndex, int32 RowIndex, float RowY, bool bTimelineHovered);
        void UpdateKeyDrags(CWorld* World, float Duration);
        void DrawBindingPopups(CWorld* World);
        void DrawTrackPopups(CWorld* World);
        void DrawDetails(CWorld* World);

        NODISCARD float TimeToX(float Time) const;
        NODISCARD float XToTime(float X) const;

        void CollectKeyTimes(TVector<float>& OutTimes) const;
        void StepToAdjacentKey(CWorld* World, int32 Direction);
        void StepFrames(CWorld* World, int32 FrameDelta);
        void FitDurationToContent();

        int32 AddBindingFromSelection(CWorld* World);
        int32 AddBinding(CWorld* World, ECS::FEntity Entity);
        void RemoveBinding(CWorld* World, int32 BindingIndex);

        NODISCARD ECS::FEntity FindSelectedEntity(CWorld* World) const;
        NODISCARD bool GetEditorView(CWorld* World, FVector3& OutLocation, FVector3& OutRotation) const;

        NODISCARD SSequenceTrack_Transform* FindTransformTrack(int32 BindingIndex) const;
        SSequenceTrack_Transform* FindOrCreateTransformTrack(int32 BindingIndex);
        void KeyTransform(CWorld* World, int32 BindingIndex);
        NODISCARD SSequenceTrack_Property* FindPropertyTrack(int32 BindingIndex, const CStruct* Component, FStringView Path) const;
        void RemoveKeyAtPlayhead(CWorld* World, int32 BindingIndex, const CStruct* Component, const TVector<FString>& Channels);
        void KeyFromView(CWorld* World, int32 BindingIndex);
        void AddCameraFromView(CWorld* World);
        void DeleteSelectedKey(CWorld* World);

        NODISCARD SSequenceTrack_CameraCut* FindCameraCutTrack() const;
        SSequenceTrack_CameraCut* FindOrCreateCameraCutTrack();
        void AddCameraCutAtPlayhead(CWorld* World);

        void AddTrackOfType(CWorld* World, CStruct* Type, int32 BindingIndex);
        void KeyTrackAtPlayhead(CWorld* World, FSequenceTrack* Track);
        void RemoveTrack(CWorld* World, int32 TrackIndex);

        void SetPreviewCameras(CWorld* World, bool bPreview);

        TStrongObjectPtr<CSequence>     Sequence;
        FSequenceInstance               Instance;
        TVector<FAutoKeyPose>           AutoKeyWatch;

        TUniquePtr<FPropertyTable>      Details;
        const void*                     DetailsTarget = nullptr;

        FString                         LastFiredEvent;
        double                          LastFiredEventTime = 0.0;

        float                           PlayTime = 0.0f;
        float                           PlayRate = 1.0f;

        // The visible span as a fraction of the sequence's length, so 1.0 fits the whole thing.
        float                           TimelineZoom = 1.0f;
        float                           TimelineScroll = 0.0f;

        float                           ViewLeft = 0.0f;
        float                           ViewWidth = 1.0f;
        float                           ViewStart = 0.0f;
        float                           ViewSeconds = 1.0f;

        int32                           SelectedBinding = Constants::kIndexNone;

        // A row's key is the time all nine channels share, so it is selected by time, which also survives a re-sort.
        int32                           SelectedKeyBinding = Constants::kIndexNone;
        float                           SelectedKeyTime = 0.0f;

        int32                           SelectedTrack = Constants::kIndexNone;
        int32                           SelectedTrackKey = Constants::kIndexNone;

        // DragEdge is -1 for the start handle, +1 for the end, and 0 for the whole clip.
        int32                           SelectedCut = Constants::kIndexNone;
        int32                           DraggingCut = Constants::kIndexNone;
        int32                           DragEdge = 0;
        float                           DragGrabOffset = 0.0f;

        const char*                     DragEditName = nullptr;

        int32                           PendingRemoveBinding = Constants::kIndexNone;
        int32                           PendingRemoveTrack = Constants::kIndexNone;

        uint8                           bBound:1 = false;
        uint8                           bPlaying:1 = false;
        uint8                           bLoop:1 = true;
        uint8                           bAutoKey:1 = false;
        uint8                           bPreviewCameras:1 = true;
        uint8                           bDraggingKey:1 = false;
        uint8                           bDraggingTrackKey:1 = false;
        uint8                           bScrubbing:1 = false;
        uint8                           bDetailsEdited:1 = false;
    };
}
