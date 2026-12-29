#include "RuntimePCH.h"
#include "LagCompensationSystem.h"

#include "Animation/SkeletalMeshUtils.h"
#include "Components/RepTransformComponent.h"
#include "Config/NetworkSettings.h"
#include "Core/Object/ObjectCore.h"
#include "World/Net/NetInterpolation.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/TransformUtils.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        const FLagCompensationHistory* HistoryOf(CWorld* World)
        {
            return World != nullptr ? World->GetEntityRegistry().Ctx().Find<FLagCompensationHistory>() : nullptr;
        }

        // Carries a point beside a body at the view time to the same place beside it now, so its present pose stands in for the one it had.
        struct FCarriedForward
        {
            FVector3 Then = FVector3(0.0f);
            FVector3 Now  = FVector3(0.0f);
            FQuat    Turn = FQuat::Identity();

            FVector3 operator()(const FVector3& Point) const { return Now + Turn * (Point - Then); }
        };

        FCarriedForward CarryForward(CWorld& World, const FLagCompensationMoment& Moment, ECS::FEntity Mesh)
        {
            for (ECS::FEntity Body = Mesh; World.IsValidEntity(Body); Body = World.GetParent(Body))
            {
                if (const TOptional<FLagCompensationSample> Then = Moment.Find(Body))
                {
                    const FTransform Now = ECS::Utils::ComputeWorldTransform(World.GetEntityRegistry(), Body);
                    return FCarriedForward{ Then->Position, Now.GetLocation(), Now.GetRotation() * Math::Inverse(Then->Rotation) };
                }
            }
            return FCarriedForward();
        }
    }

    void CLagCompensationSystem::Configure()
    {
        QueuesNoCommands();
        RequireUpdate(EUpdateStage::FrameEnd);
    }

    bool CLagCompensationSystem::HasWork(const SSystemContext& Context)
    {
        // Only a host judges shots, and a world with no hitboxes has nothing to remember.
        const CWorld* World = GetOwningWorld();
        return World != nullptr && World->IsNetServer() && !Hitboxes.IsEmpty();
    }

    void CLagCompensationSystem::OnUpdate(const SSystemContext& Context)
    {
        FLagCompensationHistory& Record = *History;
        const CNetworkSettings* Settings = GetDefault<CNetworkSettings>();
        Record.MaxRewindSeconds = Settings->MaxLagCompensationSeconds;

        // A little under the interval, so a frame landing a hair early still records rather than skipping to the next.
        const double Interval = Settings->LagCompensationRecordRate > 0.0f ? 0.9 / Settings->LagCompensationRecordRate : 0.0;
        if (Record.Count > 0 && Context.GetTime() - Record.GetNewestTime() < Interval)
        {
            return;
        }

        FLagCompensationFrame& Frame = Record.BeginRecord(Context.GetTime());
        Frame.Samples.SetNum(Hitboxes.View().Num());

        // Each worker claims its own slots, so the frame fills in parallel and is sorted by entity afterward.
        std::atomic<int32> Next{ 0 };
        Hitboxes.ParallelForEach([&](ECS::FEntity Entity, const SLagCompensationComponent& Hitbox, const SGlobalTransformComponent& Transform)
        {
            const FTransform World = Transform.Transform;
            const FVector3 Up      = World.TransformDirection(FVector3(0.0f, 1.0f, 0.0f));
            const FVector3 Scale   = World.GetScale();
            const FVector3 Center  = World.TransformPosition(Hitbox.Center);
            const float    Along   = Hitbox.HalfHeight * Scale.y;

            FLagCompensationSample& Sample = Frame.Samples[Next.fetch_add(1, std::memory_order_relaxed)];
            Sample.Entity = Entity;
            Sample.A      = Center - Up * Along;
            Sample.B      = Center + Up * Along;
            Sample.Radius = Hitbox.Radius * Math::Max(Scale.x, Scale.z);
            Sample.Position = World.GetLocation();
            Sample.Rotation = World.GetRotation();
        }, 64u);
        Frame.Samples.SetNum(Next.load(std::memory_order_relaxed));
        Record.FinishRecord();
    }

    double LagCompensation::GetViewTime(CWorld* World, ECS::FEntity Target)
    {
        if (World == nullptr)
        {
            return 0.0;
        }
        ECS::FRegistry& Registry = World->GetEntityRegistry();

        // A host draws everything as it is, so its view time is now.
        if (World->IsNetServer() || World->GetNetMode() == ENetMode::Standalone)
        {
            const FLagCompensationHistory* History = Registry.Ctx().Find<FLagCompensationHistory>();
            return History != nullptr ? History->GetNewestTime() : 0.0;
        }

        const FNetInterpClock* Clock = Registry.Ctx().Find<FNetInterpClock>();
        if (Clock == nullptr)
        {
            return 0.0;
        }
        const FNetInterpolation* Remote = Registry.IsValid(Target) ? Registry.TryGet<FNetInterpolation>(Target) : nullptr;
        const double Delay = Remote != nullptr && Remote->Delay > 0.0 ? Remote->Delay : (double)Clock->Smoothing.Delay;
        return Clock->ServerPlaybackTime - Delay;
    }

    SLagCompensatedHit LagCompensation::Raycast(CWorld* World, double ViewTime, FVector3 Origin, FVector3 Direction, float MaxDistance, float Thickness, ECS::FEntity Ignore)
    {
        return RaycastWhere(World, ViewTime, Origin, Direction, MaxDistance, Thickness, [Ignore](ECS::FEntity Entity) { return Entity != Ignore; });
    }

    SLagCompensatedHit LagCompensation::RaycastWhere(CWorld* World, double ViewTime, const FVector3& Origin, const FVector3& Direction, float MaxDistance, float Thickness, TFunctionRef<bool(ECS::FEntity)> Accept)
    {
        const FLagCompensationHistory* History = HistoryOf(World);
        return History != nullptr ? LagCompensation::Raycast(*History, ViewTime, Origin, Direction, MaxDistance, Thickness, Accept) : SLagCompensatedHit();
    }

    SRayResult LagCompensation::RaycastBones(CWorld* World, double ViewTime, FVector3 Start, FVector3 End, float Radius, ECS::FEntity Ignored)
    {
        const auto IsAnother = [World, Ignored](ECS::FEntity Mesh)
        {
            while (Mesh != Ignored && World->IsValidEntity(Mesh))
            {
                Mesh = World->GetParent(Mesh);
            }
            return Mesh != Ignored || Ignored == ECS::NullEntity;
        };
        const TOptional<SRayResult> Hit = RaycastBonesWhere(World, ViewTime, Start, End, Radius, IsAnother);
        return Hit ? *Hit : SRayResult::Miss(Start, End);
    }

    TOptional<SRayResult> LagCompensation::RaycastBonesWhere(CWorld* World, double ViewTime, const FVector3& Start, const FVector3& End, float Radius, TFunctionRef<bool(ECS::FEntity)> Accept, int32 OnlyBone)
    {
        const FLagCompensationHistory* History = HistoryOf(World);
        if (History == nullptr)
        {
            return NullOpt;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const FLagCompensationMoment Moment = History->MomentAt(ViewTime);
        TOptional<SRayResult> Nearest;
        for (const ECS::FEntity Mesh : Registry.View<ECS::Read<SSkeletalMeshComponent>>())
        {
            if (!Accept(Mesh))
            {
                continue;
            }
            const FCarriedForward Carry = CarryForward(*World, Moment, Mesh);
            const TOptional<SRayResult> Hit = SkeletalUtils::RaycastBones(Registry, Mesh, Carry(Start), Carry(End), Radius, OnlyBone);
            if (Hit && (!Nearest || Hit->Fraction < Nearest->Fraction))
            {
                Nearest = Hit;
            }
        }
        return Nearest;
    }

    TVector<ECS::FEntity> LagCompensation::OverlapSphere(CWorld* World, double ViewTime, FVector3 Center, float Radius)
    {
        TVector<ECS::FEntity> Out;
        if (const FLagCompensationHistory* History = HistoryOf(World))
        {
            LagCompensation::OverlapSphere(*History, ViewTime, Center, Radius, Out);
        }
        return Out;
    }
}
