#include "RuntimePCH.h"
#include "SceneRendererInternal.h"

namespace Lumina
{
    void FDefaultSceneRenderer::UpdateSunShadowCache(FFrameData& Frame)
    {
        LUMINA_PROFILE_SCOPE();

        const FFrameData::FGeometry::FRetainedUpload& Upload = Frame.Geometry.RetainedUpload;
        const TVector<uint32>& StreamedCasters = ScenePrimitives.GetStreamedCasters();

        FSunShadowCache::FSlotChanges Changes;
        Changes.Dirty           = TSpan<const uint32>(Upload.DirtySlots.GetData(), Upload.DirtySlots.Num());
        Changes.DirtyStatic     = TSpan<const uint32>(Upload.DirtyStaticSlots.GetData(), Upload.DirtyStaticSlots.Num());
        Changes.Deactivated     = TSpan<const uint32>(Upload.DeactivatedSlots.GetData(), Upload.DeactivatedSlots.Num());
        Changes.StreamedCasters = TSpan<const uint32>(StreamedCasters.GetData(), StreamedCasters.Num());
        Changes.bFull           = Upload.bFull || Upload.bFullStatic;

        auto& Virtual = Frame.Lighting.VirtualShadow;
        SunShadowCache.Update(Changes, ScenePrimitives, Virtual.bActive, Frame.ViewVolume.GetViewPosition());

        auto& Cache = Frame.Lighting.ShadowCache;
        if (SunShadowCache.IsActive())
        {
            Cache.SlotBits = SunShadowCache.GetSlotBits();
        }
        else
        {
            Cache.SlotBits.Reset();
        }

        // The pages under what changed draw again, and a rebuilt cache redraws every page.
        ImpostorTouchScratch.Reset();
        ScenePrimitives.GetImpostorPoints().TakeTouches(ImpostorTouchScratch);
        if (Virtual.bActive)
        {
            uint32 AllCause = VSM_CAUSE_NONE;
            SunShadowCache.TakeTouches(Virtual.Touches, AllCause);
            // Impostor points are not retained slots, so their streamed tiles clear their own pages.
            for (const FVector4& Sphere : ImpostorTouchScratch)
            {
                Virtual.Touches.Add({ .Sphere = Sphere, .Cause = VSM_CAUSE_IMPOSTOR });
            }
            // The Shadow Raster view shows how every caster rasterizes, so it redraws each cached page rather than only what moved.
            if (AnyViewIn(ESceneViewMode::ShadowRaster))
            {
                AllCause = VSM_CAUSE_REBUILT;
            }
            LUMINA_PROFILE_VALUE("Shadows/VirtualInvalidSpheres", (int64)Virtual.Touches.Num());
            LUMINA_PROFILE_VALUE("Shadows/VirtualInvalidAll", AllCause != VSM_CAUSE_NONE ? 1 : 0);
            LUMINA_PROFILE_VALUE("Shadows/CacheHeldSlots", (int64)SunShadowCache.GetHeldCount());
            if (AllCause != VSM_CAUSE_NONE)
            {
                Virtual.Touches.Reset();
                for (FVirtualShadowLevelGPU& Level : Virtual.Levels)
                {
                    Level.InvalidCause = AllCause;
                }
            }
        }

        #if !defined(LE_SHIPPING)
        if (EnumHasAnyFlags(ShownOverlays, ESceneOverlay::ShadowRedraws))
        {
            ShadowRedraws.Draw(*World, TSpan<const FVirtualShadowTouch>(Virtual.Touches.GetData(), Virtual.Touches.Num()), SunShadowCache, Virtual.bActive);
        }
        #endif
    }
}
