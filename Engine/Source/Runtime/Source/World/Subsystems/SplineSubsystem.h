#pragma once

#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Threading/Sync.h"
#include "World/ECS/Entity.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "SplineSubsystem.generated.h"

namespace Lumina
{
    // World space queries along the splines in a world, by distance rather than curve key, each spline's arc-length table built once and kept until it or its entity moves.
    REFLECT()
    class RUNTIME_API CSplineSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        // The spline's whole length in world units, 0 for an entity without one.
        FUNCTION()
        float GetLength(ECS::FEntity Spline);

        FUNCTION()
        bool IsClosedLoop(ECS::FEntity Spline);

        // A closed loop wraps any distance onto itself, and an open one clamps it to its ends.
        FUNCTION()
        FVector3 GetLocationAtDistance(ECS::FEntity Spline, float Distance);

        // The unit direction the spline runs in at Distance.
        FUNCTION()
        FVector3 GetDirectionAtDistance(ECS::FEntity Spline, float Distance);

        FUNCTION()
        FVector3 GetUpAtDistance(ECS::FEntity Spline, float Distance);

        // The points' Scale interpolated to Distance, which a spline can use to carry a width or any other size along itself.
        FUNCTION()
        FVector3 GetScaleAtDistance(ECS::FEntity Spline, float Distance);

        // The distance along the spline of its point nearest Location, searching the whole spline.
        FUNCTION()
        float FindDistanceClosestTo(ECS::FEntity Spline, FVector3 Location);

        // FindDistanceClosestTo within Range of HintDistance, for a caller that knows roughly where it was, such as a car that moved a few meters since last frame.
        FUNCTION()
        float FindDistanceClosestToNear(ECS::FEntity Spline, FVector3 Location, float HintDistance, float Range);

        void OnTeardown() override;

    private:

        struct FTable
        {
            TVector<FSplineSample> Samples;
            FMatrix4 LocalToWorld = FMatrix4(1.0f);
            float    Length = 0.0f;
            uint32   SeenTick = 0u;
            bool     bClosedLoop = false;
        };

        // The current table for Spline, rebuilt when its spline or transform changed since it was built, null without a spline. Mutex must be held.
        const FTable* FindTable(ECS::FEntity Spline);
        static float WrapDistance(const FTable& Table, float Distance);
        static FSplineSample SampleAt(const FTable& Table, float Distance);
        static float ClosestInRange(const FTable& Table, const FVector3& Location, int32 First, int32 Last);

        THashMap<ECS::FEntity, FTable> Tables;
        // Scripts query from state tree workers as well as the main thread.
        FMutex Mutex;
    };
}
