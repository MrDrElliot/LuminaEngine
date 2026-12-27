#include "RuntimePCH.h"
#include "SunShadowCache.h"

#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Scene/RenderScene/ScenePrimitiveSet.h"

namespace Lumina
{
    namespace SunShadowCacheInternal
    {
        // A slot that stopped changing this many frames ago joins the cache, so a mover is drawn per frame instead of redrawing shadow pages.
        constexpr uint32 kSettleFrames = 15u;
        // A swayer joins the cache this far past its disable distance and leaves it this far, so the GPU has already stopped its sway.
        constexpr float  kSwayHoldScale    = 1.15f;
        constexpr float  kSwayReleaseScale = 1.05f;
    }

    bool FSunShadowCache::IsCacheable(const FInstanceCullEntry& Entry)
    {
        const EInstanceFlags Flags = (EInstanceFlags)((Entry.DrawIDAndFlags >> 16u) & 0xFFFFu);
        return EnumHasAllFlags(Flags, EInstanceFlags::Active | EInstanceFlags::HasGeometry | EInstanceFlags::CastShadow)
            && (Entry.FlagsAndThinning & INSTANCE_SHADOW_CACHEABLE_BIT) != 0u;
    }

    float FSunShadowCache::GetStillDistance(const FInstanceStatic& Static) const
    {
        const float Own = Static.WPODisableDistance;
        return Own > 0.0f && SwayDistance > 0.0f ? Math::Min(Own, SwayDistance) : Math::Max(Own, SwayDistance);
    }

    bool FSunShadowCache::IsSwayCandidate(const FInstanceCullEntry& Entry, const FInstanceStatic& Static) const
    {
        const EInstanceFlags Flags = (EInstanceFlags)((Entry.DrawIDAndFlags >> 16u) & 0xFFFFu);
        return EnumHasAllFlags(Flags, EInstanceFlags::Active | EInstanceFlags::HasGeometry | EInstanceFlags::CastShadow)
            && (Entry.FlagsAndThinning & INSTANCE_SHADOW_CACHEABLE_BIT) == 0u
            && GetStillDistance(Static) > 0.0f && Static.SkinnedIndex == kNoSkinnedIndex;
    }

    bool FSunShadowCache::IsStill(const FInstanceCullEntry& Entry, const FInstanceStatic& Static, float DistanceScale) const
    {
        if (IsCacheable(Entry))
        {
            return true;
        }
        if (!IsSwayCandidate(Entry, Static))
        {
            return false;
        }
        const float Reach = GetStillDistance(Static) * DistanceScale;
        const FVector3 ToCamera = FVector3(Entry.SphereBounds) - Camera;
        return Math::Dot(ToCamera, ToCamera) > Reach * Reach;
    }

    void FSunShadowCache::AddSwayCandidate(uint32 Slot, const FScenePrimitiveSet& Primitives)
    {
        if (Slot < (uint32)bSwayCandidate.Num() && bSwayCandidate[Slot] == 0u
            && IsSwayCandidate(Primitives.GetRetainedCullEntries()[Slot], Primitives.GetRetainedStatic()[Slot]))
        {
            bSwayCandidate[Slot] = 1u;
            SwayCandidates.Add(Slot);
        }
    }

    void FSunShadowCache::UpdateSwayCandidates(const FScenePrimitiveSet& Primitives)
    {
        using namespace SunShadowCacheInternal;

        const uint32 SlotCount = Primitives.GetRetainedSlotCount();
        const FInstanceCullEntry* Entries = Primitives.GetRetainedCullEntries();
        const FInstanceStatic*    Statics = Primitives.GetRetainedStatic();

        const auto IsLive = [this, SlotCount, Entries, Statics](uint32 Slot)
        {
            return Slot < SlotCount && IsSwayCandidate(Entries[Slot], Statics[Slot]);
        };

        // Every swaying plant is a candidate, so the parallel pass reads them all and only the few that flip reach the serial bookkeeping.
        Jobs::ParallelFilter(SwayCandidates, SwayScratch, SwayMask, [this, Entries, Statics, &IsLive](uint32 Slot)
        {
            if (!IsLive(Slot))
            {
                return true;
            }
            return HeldSpheres[Slot].w >= 0.0f ? !IsStill(Entries[Slot], Statics[Slot], kSwayReleaseScale)
                                               : ChangedFrame[Slot] == 0u && IsStill(Entries[Slot], Statics[Slot], kSwayHoldScale);
        });

        bool bAnyDropped = false;
        for (const uint32 Slot : SwayScratch)
        {
            if (!IsLive(Slot))
            {
                if (Slot < (uint32)bSwayCandidate.Num())
                {
                    bSwayCandidate[Slot] = 0u;
                }
                bAnyDropped = true;
                continue;
            }
            Release(Slot, VSM_CAUSE_SWAY);
            MarkChanged(Slot);
        }
        if (bAnyDropped)
        {
            SwayCandidates.RemoveAll([this](uint32 Slot) { return Slot >= (uint32)bSwayCandidate.Num() || bSwayCandidate[Slot] == 0u; });
        }
    }

    void FSunShadowCache::Hold(uint32 Slot, const FScenePrimitiveSet& Primitives)
    {
        HeldCount += HeldSpheres[Slot].w < 0.0f ? 1u : 0u;
        HeldSpheres[Slot] = Primitives.GetRetainedCullEntries()[Slot].SphereBounds;
        HeldEntities[Slot] = Primitives.GetRetainedStatic()[Slot].EntityID;
        SlotBits[Slot >> 5u] |= 1u << (Slot & 31u);
    }

    uint32 FSunShadowCache::GetChangeCause(uint32 Slot, const FScenePrimitiveSet& Primitives, bool bStreamed) const
    {
        const FInstanceCullEntry& Entry = Primitives.GetRetainedCullEntries()[Slot];
        const EInstanceFlags Flags = (EInstanceFlags)((Entry.DrawIDAndFlags >> 16u) & 0xFFFFu);
        if (!EnumHasAnyFlags(Flags, EInstanceFlags::Active) || Primitives.GetRetainedStatic()[Slot].EntityID != HeldEntities[Slot])
        {
            return VSM_CAUSE_REMOVED;
        }
        return bStreamed || Entry.SphereBounds != HeldSpheres[Slot] ? VSM_CAUSE_MOVED : VSM_CAUSE_CHANGED;
    }

    void FSunShadowCache::Release(uint32 Slot, uint32 Cause)
    {
        if (HeldSpheres[Slot].w < 0.0f)
        {
            return;
        }
        Touched.Add({ .Sphere = HeldSpheres[Slot], .Cause = Cause, .EntityID = HeldEntities[Slot] });
        HeldSpheres[Slot].w = -1.0f;
        --HeldCount;
        SlotBits[Slot >> 5u] &= ~(1u << (Slot & 31u));
    }

    void FSunShadowCache::MarkChanged(uint32 Slot)
    {
        if (ChangedFrame[Slot] == 0u)
        {
            Settling.Add(Slot);
        }
        ChangedFrame[Slot] = Frame;
    }

    void FSunShadowCache::HoldAll(const FScenePrimitiveSet& Primitives)
    {
        using namespace SunShadowCacheInternal;

        const uint32 SlotCount = Primitives.GetRetainedSlotCount();
        const FInstanceCullEntry* Entries = Primitives.GetRetainedCullEntries();
        const FInstanceStatic*    Statics = Primitives.GetRetainedStatic();

        SlotBits.Init(0u, (int32)RenderUtils::GetGroupCount(SlotCount, 32u));
        HeldSpheres.Init(FVector4(0.0f, 0.0f, 0.0f, -1.0f), (int32)SlotCount);
        HeldEntities.Init(0u, (int32)SlotCount);
        HeldCount = 0u;
        ChangedFrame.Init(0u, (int32)SlotCount);
        bSwayCandidate.Init(0u, (int32)SlotCount);
        Settling.Reset();
        SwayCandidates.Reset();

        for (uint32 Slot = 0; Slot < SlotCount; ++Slot)
        {
            AddSwayCandidate(Slot, Primitives);
            if (IsStill(Entries[Slot], Statics[Slot], kSwayHoldScale))
            {
                Hold(Slot, Primitives);
            }
        }
        bTouchedAll = true;
    }

    void FSunShadowCache::Resize(uint32 SlotCount)
    {
        for (uint32 Slot = SlotCount; Slot < (uint32)HeldSpheres.Num(); ++Slot)
        {
            Release(Slot, VSM_CAUSE_REMOVED);
        }
        const auto Fit = [](auto& Array, uint32 Count, const auto& Fill)
        {
            Array.SetNum((int32)Count, Fill);
            // A trimmed slot range gives its memory back rather than holding the session's peak.
            if ((uint32)Array.Max() > Count * 2u)
            {
                Array.Shrink();
            }
        };
        Fit(HeldSpheres, SlotCount, FVector4(0.0f, 0.0f, 0.0f, -1.0f));
        Fit(HeldEntities, SlotCount, 0u);
        Fit(ChangedFrame, SlotCount, 0u);
        Fit(bSwayCandidate, SlotCount, (uint8)0u);
        Fit(SlotBits, RenderUtils::GetGroupCount(SlotCount, 32u), 0u);
    }

    void FSunShadowCache::SettleChanged(const FScenePrimitiveSet& Primitives)
    {
        using namespace SunShadowCacheInternal;

        const uint32 SlotCount = Primitives.GetRetainedSlotCount();
        const FInstanceCullEntry* Entries = Primitives.GetRetainedCullEntries();
        const FInstanceStatic*    Statics = Primitives.GetRetainedStatic();

        int32 Kept = 0;
        for (const uint32 Slot : Settling)
        {
            if (Slot >= SlotCount || ChangedFrame[Slot] == 0u)
            {
                continue;
            }
            if (Frame - ChangedFrame[Slot] < kSettleFrames)
            {
                Settling[Kept++] = Slot;
                continue;
            }

            ChangedFrame[Slot] = 0u;
            AddSwayCandidate(Slot, Primitives);
            if (IsStill(Entries[Slot], Statics[Slot], kSwayHoldScale))
            {
                Hold(Slot, Primitives);
                Touched.Add({ .Sphere = HeldSpheres[Slot], .Cause = VSM_CAUSE_SETTLED, .EntityID = HeldEntities[Slot] });
            }
        }
        Settling.SetNum(Kept);
    }

    void FSunShadowCache::Update(const FSlotChanges& Changes, const FScenePrimitiveSet& Primitives, bool bHasSunShadow, const FVector3& InCamera)
    {
        Camera = InCamera;
        // Zero marks a settled slot, so the count skips it on wrap.
        Frame = Frame + 1u == 0u ? 1u : Frame + 1u;

        if (!bHasSunShadow || !bEnabled)
        {
            if (bActive)
            {
                Reset();
            }
            return;
        }

        const uint32 SlotCount = Primitives.GetRetainedSlotCount();
        if (!bActive || Changes.bFull || HeldSwayDistance != SwayDistance)
        {
            HoldAll(Primitives);
            HeldSwayDistance = SwayDistance;
            bActive = true;
        }
        else
        {
            Resize(SlotCount);

            const FInstanceCullEntry* Entries = Primitives.GetRetainedCullEntries();
            const FInstanceStatic*    Statics = Primitives.GetRetainedStatic();
            const auto Change = [this, SlotCount, Entries, Statics, &Primitives](uint32 Slot, bool bStreamed)
            {
                if (Slot >= SlotCount)
                {
                    return;
                }
                Release(Slot, GetChangeCause(Slot, Primitives, bStreamed));
                // A slot that can never be held, such as a skinned mover, would only sit in the settle list, and a flag change comes back dirty.
                if (IsCacheable(Entries[Slot]) || IsSwayCandidate(Entries[Slot], Statics[Slot]))
                {
                    MarkChanged(Slot);
                }
            };
            // Most moved slots are skinned movers that can never be held, so only the few that can reach the serial bookkeeping.
            const auto Matters = [this, SlotCount, Entries, Statics](uint32 Slot)
            {
                return Slot < SlotCount && (HeldSpheres[Slot].w >= 0.0f || IsCacheable(Entries[Slot]) || IsSwayCandidate(Entries[Slot], Statics[Slot]));
            };
            const auto ChangeEach = [this, &Matters, &Change](const TSpan<const uint32>& List, bool bStreamed)
            {
                Jobs::ParallelFilter(List, ChangedScratch, ChangedMask, Matters);
                for (const uint32 Slot : ChangedScratch)
                {
                    Change(Slot, bStreamed);
                }
            };
            ChangeEach(Changes.Dirty, false);
            ChangeEach(Changes.DirtyStatic, false);
            ChangeEach(Changes.Deactivated, false);
            ChangeEach(Changes.StreamedCasters, true);

            UpdateSwayCandidates(Primitives);
            SettleChanged(Primitives);
        }
    }

    void FSunShadowCache::Reset()
    {
        SlotBits.Reset();
        HeldSpheres.Reset();
        HeldEntities.Reset();
        HeldCount = 0u;
        ChangedFrame.Reset();
        Settling.Reset();
        SwayCandidates.Reset();
        bSwayCandidate.Reset();
        Touched.Reset();
        bTouchedAll = true;
        bActive = false;
    }
}
