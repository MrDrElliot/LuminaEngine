#include "RuntimePCH.h"
#include "SplineSubsystem.h"

#include "World/World.h"

namespace Lumina
{
    void CSplineSubsystem::OnTeardown()
    {
        TScopeLock<FMutex> Lock(Mutex);
        Tables.Reset();
    }

    const CSplineSubsystem::FTable* CSplineSubsystem::FindTable(ECS::FEntity Spline)
    {
        CWorld* World = GetWorld();
        if (World == nullptr)
        {
            return nullptr;
        }
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const ECS::TComponentStorage<SSplineComponent> Storage = Registry.FindStorage<SSplineComponent>();
        const SSplineComponent* Component = Storage ? Storage.TryRead(Spline) : nullptr;
        if (Component == nullptr || Component->GetNumSegments() == 0)
        {
            Tables.Remove(Spline);
            return nullptr;
        }

        const FMatrix4 LocalToWorld = World->GetEntityTransform(Spline).GetMatrix();
        FTable* Table = Tables.Find(Spline);
        if (Table != nullptr && Table->LocalToWorld == LocalToWorld && !Storage.GetSet()->HasChangedSince(Spline, Table->SeenTick))
        {
            return Table;
        }

        FTable& Built = Table != nullptr ? *Table : Tables.FindOrAdd(Spline);
        Built.SeenTick     = ECS::FSparseSet::AdvanceChangeTick();
        Built.LocalToWorld = LocalToWorld;
        Built.bClosedLoop  = Component->bClosedLoop;
        Built.Length       = BuildSplineSamples(*Component, LocalToWorld, Built.Samples);
        return &Built;
    }

    float CSplineSubsystem::WrapDistance(const FTable& Table, float Distance)
    {
        if (!Table.bClosedLoop || Table.Length <= 0.0f)
        {
            return Distance;
        }
        const float Wrapped = Math::FMod(Distance, Table.Length);
        return Wrapped < 0.0f ? Wrapped + Table.Length : Wrapped;
    }

    FSplineSample CSplineSubsystem::SampleAt(const FTable& Table, float Distance)
    {
        return SampleSplineAtDistance(Table.Samples, Table.Length, WrapDistance(Table, Distance));
    }

    float CSplineSubsystem::ClosestInRange(const FTable& Table, const FVector3& Location, int32 First, int32 Last)
    {
        // Samples are uniform in distance, so a segment's start index times the step is its distance along.
        const int32 Count = Table.Samples.Num();
        const float Step  = Table.Length / (float)(Count - 1);
        float BestDistanceSq = FLT_MAX;
        float BestAlong = 0.0f;
        for (int32 Raw = First; Raw < Last; ++Raw)
        {
            // A closed loop's last sample sits on its first, so its segments wrap over Count - 1 of them.
            const int32 Index = Table.bClosedLoop ? ((Raw % (Count - 1)) + (Count - 1)) % (Count - 1) : Math::Clamp(Raw, 0, Count - 2);
            const FVector3 A = Table.Samples[Index].Position;
            const FVector3 Segment = Table.Samples[Index + 1].Position - A;
            const float SegmentSq = Math::Dot(Segment, Segment);
            const float Alpha = SegmentSq > 1.0e-12f ? Math::Clamp(Math::Dot(Location - A, Segment) / SegmentSq, 0.0f, 1.0f) : 0.0f;
            const FVector3 Offset = Location - (A + Segment * Alpha);
            const float DistanceSq = Math::Dot(Offset, Offset);
            if (DistanceSq < BestDistanceSq)
            {
                BestDistanceSq = DistanceSq;
                BestAlong = ((float)Index + Alpha) * Step;
            }
        }
        return BestAlong;
    }

    float CSplineSubsystem::GetLength(ECS::FEntity Spline)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        return Table != nullptr ? Table->Length : 0.0f;
    }

    bool CSplineSubsystem::IsClosedLoop(ECS::FEntity Spline)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        return Table != nullptr && Table->bClosedLoop;
    }

    FVector3 CSplineSubsystem::GetLocationAtDistance(ECS::FEntity Spline, float Distance)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        return Table != nullptr ? SampleAt(*Table, Distance).Position : FVector3(0.0f);
    }

    FVector3 CSplineSubsystem::GetDirectionAtDistance(ECS::FEntity Spline, float Distance)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        return Table != nullptr ? SampleAt(*Table, Distance).Tangent : FVector3(0.0f, 0.0f, 1.0f);
    }

    FVector3 CSplineSubsystem::GetUpAtDistance(ECS::FEntity Spline, float Distance)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        return Table != nullptr ? SampleAt(*Table, Distance).Up : FVector3(0.0f, 1.0f, 0.0f);
    }

    FVector3 CSplineSubsystem::GetScaleAtDistance(ECS::FEntity Spline, float Distance)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        return Table != nullptr ? SampleAt(*Table, Distance).Scale : FVector3(1.0f);
    }

    float CSplineSubsystem::FindDistanceClosestTo(ECS::FEntity Spline, FVector3 Location)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        if (Table == nullptr || Table->Samples.Num() < 2)
        {
            return 0.0f;
        }
        return ClosestInRange(*Table, Location, 0, Table->Samples.Num() - 1);
    }

    float CSplineSubsystem::FindDistanceClosestToNear(ECS::FEntity Spline, FVector3 Location, float HintDistance, float Range)
    {
        TScopeLock<FMutex> Lock(Mutex);
        const FTable* Table = FindTable(Spline);
        if (Table == nullptr || Table->Samples.Num() < 2)
        {
            return 0.0f;
        }
        const int32 Count = Table->Samples.Num();
        const float Step  = Table->Length / (float)(Count - 1);
        // A range covering the whole spline searches it once rather than wrapping over itself.
        if (Range <= 0.0f || Range * 2.0f >= Table->Length)
        {
            return ClosestInRange(*Table, Location, 0, Count - 1);
        }
        const float Hint = WrapDistance(*Table, HintDistance);
        const int32 First = (int32)Math::Floor((Hint - Range) / Step);
        const int32 Last  = (int32)Math::Ceil((Hint + Range) / Step) + 1;
        const float Found = ClosestInRange(*Table, Location, First, Last);
        return WrapDistance(*Table, Found);
    }
}
