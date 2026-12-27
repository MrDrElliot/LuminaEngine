#pragma once

#include "Containers/Span.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"

#include <atomic>

namespace Lumina
{
    class FScenePrimitiveSet;

    // Which retained slots the sun's static shadow pages hold, and the spheres where a held caster changed so the pages under them draw again.
    class RUNTIME_API FSunShadowCache
    {
    public:
        // What one frame changed in the retained slots, as the retained upload saw it.
        struct FSlotChanges
        {
            TSpan<const uint32> Dirty;
            TSpan<const uint32> DirtyStatic;
            TSpan<const uint32> Deactivated;
            // Blocks of kInstanceCullBlockSize slots holding a mover that skipped the CPU copies.
            TSpan<const uint32> StreamedBlocks;
            // The unskinned casters among those movers.
            TSpan<const uint32> StreamedCasters;
            bool                bFull = false;
        };

        // Set by the sun's extract ahead of this frame's update.
        void SetEnabled(bool bInEnabled) { bEnabled = bInEnabled; }
        // Camera distance past which every swaying caster holds still in the shadow pages, 0 leaving that to each instance's own disable distance.
        void SetSwayDistance(float Distance) { SwayDistance = Distance; }

        // Camera is where the GPU measures each instance's sway-off distance from, so a swaying caster far past it holds still.
        void Update(const FSlotChanges& Changes, const FScenePrimitiveSet& Primitives, bool bHasSunShadow, const FVector3& Camera);

        // Where static shadow went stale since the last call, and the cause of redrawing every page or VSM_CAUSE_NONE.
        void TakeTouches(TVector<FVirtualShadowTouch>& OutTouches, uint32& OutAllCause)
        {
            OutTouches = Move(Touched);
            Touched.Reset();
            const uint32 Requested = RequestedCause.exchange(VSM_CAUSE_NONE, std::memory_order_relaxed);
            OutAllCause = bTouchedAll ? VSM_CAUSE_REBUILT : Requested;
            bTouchedAll = false;
        }

        // From the render thread, when static pages were drawn without every caster they should hold.
        void RequestInvalidateAll(uint32 Cause) { RequestedCause.store(Cause, std::memory_order_relaxed); }

        bool IsActive() const { return bActive; }
        uint32 GetHeldCount() const { return HeldCount; }
        // Slots that moved lately and draw every frame until they come to rest.
        uint32 GetSettlingCount() const { return (uint32)Settling.Num(); }

        // One bit per retained slot the cache holds, the split every shadow level's static and dynamic views cull against.
        const TVector<uint32>& GetSlotBits() const { return SlotBits; }

        void Reset();

    private:
        static bool IsCacheable(const FInstanceCullEntry& Entry);
        // A caster whose only motion is its material's sway, which the GPU turns off past the instance's disable distance.
        bool IsSwayCandidate(const FInstanceCullEntry& Entry, const FInstanceStatic& Static) const;
        // The nearer of the instance's own disable distance and the renderer's shadow sway distance, 0 when neither is set.
        float GetStillDistance(const FInstanceStatic& Static) const;
        bool IsStill(const FInstanceCullEntry& Entry, const FInstanceStatic& Static, float DistanceScale) const;
        void AddSwayCandidate(uint32 Slot, const FScenePrimitiveSet& Primitives);
        // Sends a held swayer that came near back to the per-frame pages, and a far one toward the cache.
        void UpdateSwayCandidates(const FScenePrimitiveSet& Primitives);

        void HoldAll(const FScenePrimitiveSet& Primitives);
        void Resize(uint32 SlotCount);
        void Hold(uint32 Slot, const FScenePrimitiveSet& Primitives);
        void Release(uint32 Slot, uint32 Cause);
        // Why a held slot that changed no longer matches its pages. A streamed mover's CPU copies are stale, so they say nothing.
        uint32 GetChangeCause(uint32 Slot, const FScenePrimitiveSet& Primitives, bool bStreamed) const;
        void MarkChanged(uint32 Slot);
        void SettleChanged(const FScenePrimitiveSet& Primitives);

        TVector<uint32>   SlotBits;
        // The sphere each held slot was drawn at, so a slot that moves clears the pages holding its old shadow.
        TVector<FVector4> HeldSpheres;
        // The entity each held slot belonged to, since a freed slot can change hands before its pages clear.
        TVector<uint32>   HeldEntities;
        // The frame a slot last changed, 0 while it is held or ineligible.
        TVector<uint32>   ChangedFrame;
        TVector<uint32>   Settling;
        TVector<uint32>   SwayCandidates;
        TVector<uint8>    bSwayCandidate;
        // The moved slots that can be held or already are, filtered in parallel each update.
        TVector<uint32>   ChangedScratch;
        TVector<uint8>    ChangedMask;
        TVector<uint32>   SwayScratch;
        TVector<uint8>    SwayMask;
        FVector3          Camera = FVector3(0.0f);
        float             SwayDistance = 0.0f;
        // The sway distance the held set was built with, so a new one rebuilds it.
        float             HeldSwayDistance = 0.0f;

        TVector<FVirtualShadowTouch> Touched;
        bool                         bTouchedAll = false;
        std::atomic<uint32>          RequestedCause{ VSM_CAUSE_NONE };

        uint32                       Frame = 0;
        uint32                       HeldCount = 0;
        bool                         bEnabled = false;
        bool                         bActive = false;
    };
}
