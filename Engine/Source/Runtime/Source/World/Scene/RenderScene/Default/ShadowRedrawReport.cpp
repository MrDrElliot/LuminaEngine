#include "RuntimePCH.h"
#include "ShadowRedrawReport.h"

#if !defined(LE_SHIPPING)

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/Vertex.h"
#include "SunShadowCache.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/World.h"
#include "World/WorldDebugInterface.h"

namespace Lumina
{
    namespace ShadowRedrawReportInternal
    {
        constexpr double kRateWindowSeconds   = 1.0;
        constexpr double kCulpritSeconds      = 3.0;
        constexpr float  kSphereSeconds       = 1.0f;
        constexpr int32  kMaxMarked           = 64;
        constexpr int32  kMaxListed           = 8;
        constexpr uint32 kNoEntity            = ~0u;

        constexpr const char* kCauseNames[] =
        {
            "Unknown", "New in view", "Sun turned", "Shadow range or pool resized", "Shadow cache rebuilt", "Moved",
            "Changed in place", "Removed or hidden", "Came to rest", "Sway came near", "Distant foliage changed",
        };
        static_assert(std::size(kCauseNames) == VSM_CAUSE_COUNT, "Every VSM_CAUSE_* needs a name.");

        constexpr uint32 kCauseColors[] = { VSM_CAUSE_COLORS };
        static_assert(std::size(kCauseColors) == VSM_CAUSE_COUNT, "Every VSM_CAUSE_* needs a color.");

        const FVector4 kTextColor(0.9f, 0.9f, 0.9f, 1.0f);

        // Lightened, so a cause still reads over pages tinted with its own color.
        FVector4 GetTextColor(uint32 Cause)
        {
            return Math::Lerp(UnpackColor(kCauseColors[Cause]), FVector4(1.0f), 0.45f);
        }

        // Shapes go through the scene's tonemapping, so they take linear color where text takes the stored one.
        FVector4 GetShapeColor(uint32 Cause)
        {
            const FVector4 Color = UnpackColor(kCauseColors[Cause]);
            return FVector4(Math::Pow(Color.r, 2.2f), Math::Pow(Color.g, 2.2f), Math::Pow(Color.b, 2.2f), 1.0f);
        }

        FString DescribeCauses(uint32 CauseBits)
        {
            FString Text;
            for (uint32 Cause = 0; Cause < VSM_CAUSE_COUNT; ++Cause)
            {
                if ((CauseBits & (1u << Cause)) != 0u)
                {
                    Text += Text.IsEmpty() ? "" : ", ";
                    Text += kCauseNames[Cause];
                }
            }
            return Text;
        }

        FString GetCulpritName(const ECS::FRegistry& Registry, uint32 EntityID)
        {
            const ECS::FEntity Entity = (ECS::FEntity)EntityID;
            if (!Registry.IsValid(Entity))
            {
                return Format("Destroyed entity {}", Entity.GetIndex());
            }
            const SNameComponent* Name = Registry.TryGet<ECS::Read<SNameComponent>>(Entity);
            return Name != nullptr && !Name->Name.IsNone() ? Name->Name.ToString() : Format("Entity {}", Entity.GetIndex());
        }
    }

    void FShadowRedrawReport::AddPages(TSpan<const uint32> PagesByCause)
    {
        for (uint32 Cause = 0; Cause < VSM_CAUSE_COUNT; ++Cause)
        {
            PendingPages[Cause].fetch_add(PagesByCause[Cause], std::memory_order_relaxed);
        }
    }

    void FShadowRedrawReport::UpdateRates(double Now)
    {
        using namespace ShadowRedrawReportInternal;

        const double Elapsed = Now - WindowStart;
        if (Elapsed < kRateWindowSeconds)
        {
            return;
        }
        // A longer gap means the overlay was closed, so what piled up meanwhile is not a rate.
        const bool bWatched = Elapsed < 2.0 * kRateWindowSeconds;
        for (uint32 Cause = 0; Cause < VSM_CAUSE_COUNT; ++Cause)
        {
            const uint32 Pages = PendingPages[Cause].exchange(0u, std::memory_order_relaxed);
            PagesPerSecond[Cause] = bWatched ? (uint32)((double)Pages / Elapsed + 0.5) : 0u;
        }
        WindowStart = Now;
    }

    void FShadowRedrawReport::GatherCulprits(TSpan<const FVirtualShadowTouch> Touches, double Now)
    {
        using namespace ShadowRedrawReportInternal;

        for (const FVirtualShadowTouch& Touch : Touches)
        {
            if (Touch.EntityID == kNoEntity)
            {
                continue;
            }
            FCulprit& Culprit = Culprits.FindOrAdd(Touch.EntityID);
            Culprit.EntityID   = Touch.EntityID;
            Culprit.LastCause  = Touch.Cause;
            Culprit.CauseBits |= 1u << Touch.Cause;
            // A mesh touches once per surface, so only the first counts and the widest is the one drawn.
            if (Culprit.LastTime != Now)
            {
                ++Culprit.Count;
                Culprit.Sphere = Touch.Sphere;
            }
            else if (Touch.Sphere.w > Culprit.Sphere.w)
            {
                Culprit.Sphere = Touch.Sphere;
            }
            Culprit.LastTime = Now;
        }

        Culprits.RemoveAll([Now](const auto& Entry) { return Now - Entry.Value.LastTime > kCulpritSeconds; });

        Ranked.Reset();
        for (const auto& [EntityID, Culprit] : Culprits)
        {
            Ranked.Add(Culprit);
        }
        Algo::Sort(Ranked, [](const FCulprit& A, const FCulprit& B) { return A.Count != B.Count ? A.Count > B.Count : A.EntityID < B.EntityID; });
    }

    void FShadowRedrawReport::Draw(CWorld& World, TSpan<const FVirtualShadowTouch> Touches, const FSunShadowCache& Cache, bool bSunShadow)
    {
        using namespace ShadowRedrawReportInternal;

        FWorldDebugInterface& Debug = *World.GetDebugInterface(ESceneOverlay::ShadowRedraws);
        const ECS::FRegistry& Registry = World.GetEntityRegistry();
        const double Now = PlatformTime::Seconds();
        UpdateRates(Now);
        GatherCulprits(Touches, Now);

        if (!bSunShadow)
        {
            Debug.DrawText("Shadow page redraws | no sun here casts a shadow", kTextColor);
            return;
        }

        uint32 Total = 0;
        for (const uint32 Pages : PagesPerSecond)
        {
            Total += Pages;
        }
        Debug.DrawText(Format("Shadow page redraws | {} a second | {} caster surfaces cached, {} moving", Total, Cache.GetHeldCount(), Cache.GetSettlingCount()), kTextColor);
        if (!Cache.IsActive())
        {
            Debug.DrawText("  This sun does not cache still casters, so every one of them draws each frame", kTextColor);
        }
        for (uint32 Cause = 0; Cause < VSM_CAUSE_COUNT; ++Cause)
        {
            if (PagesPerSecond[Cause] > 0u)
            {
                Debug.DrawText(Format("  {} | {} pages", kCauseNames[Cause], PagesPerSecond[Cause]), GetTextColor(Cause));
            }
        }

        const auto DrawTouch = [&Debug](const FVector4& Sphere, uint32 Cause)
        {
            Debug.DrawSphere(FVector3(Sphere), Sphere.w, GetShapeColor(Cause), 1.5f, /*bDepthTest*/ false, kSphereSeconds);
        };
        for (int32 i = 0, Unnamed = 0; i < Touches.Num() && Unnamed < kMaxMarked; ++i)
        {
            if (Touches[i].EntityID == kNoEntity)
            {
                DrawTouch(Touches[i].Sphere, Touches[i].Cause);
                ++Unnamed;
            }
        }

        for (int32 i = 0; i < Math::Min(Ranked.Num(), kMaxMarked); ++i)
        {
            const FCulprit& Culprit = Ranked[i];
            const FVector4  Color   = GetTextColor(Culprit.LastCause);
            const FString   Name    = GetCulpritName(Registry, Culprit.EntityID);
            const FString   Causes  = DescribeCauses(Culprit.CauseBits);
            if (Culprit.LastTime == Now)
            {
                DrawTouch(Culprit.Sphere, Culprit.LastCause);
            }
            if (i < kMaxListed)
            {
                Debug.DrawText(Format("    {} x{} | {}", Name, Culprit.Count, Causes), Color);
            }
            Debug.DrawWorldText(Format("{}\n{}", Name, Causes), FVector3(Culprit.Sphere) + FVector3(0.0f, Culprit.Sphere.w, 0.0f), Color, 0.6f, /*bBackground*/ true);
        }
    }
}

#endif
