#pragma once

#include "World/Entity/Systems/SystemResources.h"
#include "World/ECS/Registry.h"

#include "Containers/Function.h"
#include "Containers/Vector.h"
#include "Core/LuminaMacros.h"
#include "Core/Object/ObjectMacros.h"
#include "TimerManager.generated.h"

namespace Lumina
{
    // Opaque handle from FTimerManager::SetTimer, generational so a stale handle reports inactive after its slot is recycled.
    REFLECT()
    struct RUNTIME_API STimerHandle
    {
        GENERATED_BODY()

        STimerHandle() = default;
        explicit STimerHandle(ECS::FEntity InEntity) : Id(static_cast<uint32>(InEntity) + 1) {}

        // One past the packed entity, so a zeroed handle from either language names nothing.
        PROPERTY(Hidden)
        uint32 Id = 0;

        ECS::FEntity Entity() const { return ECS::FEntity::FromPacked(Id - 1); }
        bool IsValid() const      { return Id != 0; }
        void Invalidate()         { Id = 0; }

        bool operator==(const STimerHandle& Other) const { return Id == Other.Id; }
    };

    // Per-world one-shot and looping callbacks against the world's delta time, advancing only while unpaused.
    class RUNTIME_API FTimerManager : public ECS::FResource
    {
    public:

        using FTimerCallback = TFunction<void()>;

        FTimerManager() = default;
        ~FTimerManager();
        LE_NO_COPYMOVE(FTimerManager);

        STimerHandle SetTimer(float Rate, FTimerCallback Callback, bool bLoop = false, float FirstDelay = -1.0f);
        STimerHandle SetTimerForEntity(ECS::FEntity Owner, float Rate, FTimerCallback Callback, bool bLoop = false, float FirstDelay = -1.0f);

        void ClearTimer(STimerHandle& Handle);
        void Clear();

        bool  IsTimerActive(STimerHandle Handle) const;
        float GetTimerRemaining(STimerHandle Handle) const;
        float GetTimerElapsed(STimerHandle Handle) const;

        void SetTimerPaused(STimerHandle Handle, bool bPause);

        // Counts down without running a callback, so it is safe beside other systems. Due timers wait for FireDue.
        void Tick(float DeltaTime);

        // Main thread. Runs the timers the last Tick found due, then re-arms or destroys each.
        void FireDue();

        NODISCARD bool HasDue() const { return !DueTimers.IsEmpty(); }

        // The registry owners live in, so a timer set for an entity stops once that entity is destroyed.
        void SetWorldRegistry(const ECS::FRegistry* InRegistry) { WorldRegistry = InRegistry; }

    private:

        void FireTimer(ECS::FEntity Entity);

        struct FTimer
        {
            float               Rate            = 0.0f;
            float               Remaining       = 0.0f;
            bool                bLoop           = false;
            bool                bPaused         = false;
            bool                bPendingDestroy = false;
            ECS::FEntity        Owner           = ECS::NullEntity;
            FTimerCallback      NativeCallback;
        };

        ECS::FEntity CreateTimer(float Rate, bool bLoop, float FirstDelay, ECS::FEntity Owner, FTimerCallback NativeCallback);

        NODISCARD bool IsOwnerGone(const FTimer& Timer) const;

        mutable ECS::FRegistry  Registry;
        TVector<ECS::FEntity>   DueTimers;
        const ECS::FRegistry*   WorldRegistry = nullptr;
    };
}
