#include "RuntimePCH.h"
#include "AnimationSystem.h"
#include "KinematicsSystem.h"
#include "World/ECS/Registry.h"

#include "Core/Console/ConsoleVariable.h"

#include "Animation/AnimGpuClip.h"
#include "Animation/AnimationGraphVM.h"
#include "Animation/BoneLOD.h"
#include "Platform/Time/PlatformTime.h"
#include "Animation/RootMotion.h"
#include "Animation/SkeletalMeshUtils.h"
#include "Animation/TaskSystem/AnimTaskExecutor.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Core/Object/ObjectIterator.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Physics/PhysicsScene.h"
#include "Renderer/MeshData.h"
#include "TaskSystem/TaskSystem.h"
#include "TaskSystem/Fork/ForkRuntime.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/AnimationGraphComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/FollowerPoseComponent.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/KinematicsSystem.h"
#include "World/Entity/Systems/SignificanceSystem.h"
#include "World/Entity/Systems/SystemResources.h"
#include "World/World.h"
#include "World/WorldTypes.h"
#include "Log/Log.h"
#include "Renderer/SkeletonResource.h"
#include "Containers/StringFormat.h"
#include "Core/Math/Hash/Hash.h"

namespace Lumina
{
    // Slack so brief occlusion or culling flicker does not stutter the pose.
    static constexpr double kAnimVisibilityGrace = 0.25;
    // Seconds a play started on another peer takes to blend in, whose own blend time is not sent.
    constexpr float kRemotePlayBlend = 0.15f;

    namespace AnimationSystemInternal
    {
        // Names are the only thing two skeletons reliably share, so the map is built from them once.
        void BuildFollowerBoneMap(SFollowerPoseComponent& Follower, const FSkeletonResource& LeaderSkeleton,
                                  const FSkeletonResource& FollowerSkeleton)
        {
            const int32 NumFollowerBones = FollowerSkeleton.GetNumBones();

            Follower.BoneMap.Init(Constants::kIndexNone, NumFollowerBones);
            Follower.BindFixups.Init(FMatrix4(1.0f), NumFollowerBones);

            int32 NumMatched = 0;
            for (int32 i = 0; i < NumFollowerBones; ++i)
            {
                const int32 LeaderIndex = LeaderSkeleton.FindBoneIndex(FollowerSkeleton.GetBone(i).Name);
                if (LeaderIndex == Constants::kIndexNone)
                {
                    continue;
                }

                Follower.BoneMap[i] = LeaderIndex;

                // The leader hands over a skinning matrix, which carries its own bind pose folded in.
                const FMatrix4 LeaderBind = Math::Inverse(LeaderSkeleton.GetBone(LeaderIndex).InvBindMatrix);
                Follower.BindFixups[i] = LeaderBind * FollowerSkeleton.GetBone(i).InvBindMatrix;
                ++NumMatched;
            }

            Follower.MappedLeaderSkeleton   = &LeaderSkeleton;
            Follower.MappedFollowerSkeleton = &FollowerSkeleton;

            if (NumMatched == 0 && Follower.bWarnOnMissingBones && !Follower.bWarnedNoMatch)
            {
                Follower.bWarnedNoMatch = true;
                LOG_WARN("Follower pose: '{}' shares no bone names with leader skeleton '{}', so it will not follow it.",
                         FollowerSkeleton.Name.ToString(), LeaderSkeleton.Name.ToString());
            }
            else if (NumMatched > 0)
            {
                Follower.bWarnedNoMatch = false;
            }
        }

        // A leader that is hidden or culled still animates while a follower is drawn, at the closest follower's detail.
        template<typename TFollowers, typename TLinks, typename TMeshes>
        void RaiseLeaderDemand(const SSystemContext& Context, TFollowers& Followers, const TLinks& Links, const TMeshes& Meshes,
                               TVector<THashMap<ECS::FEntity, FAnimLeaderDemand>>& DemandBySlot,
                               THashSet<ECS::FEntity>& TakenFromFollowers, double Now)
        {
            // Thousands of followers share a handful of leaders, so each worker folds its followers per leader and only the leaders are merged.
            DemandBySlot.SetNum(Jobs::GetNumThreadSlots());
            for (THashMap<ECS::FEntity, FAnimLeaderDemand>& Slot : DemandBySlot)
            {
                Slot.Reset();
            }
            Followers.ParallelForEach([&](ECS::FEntity Entity, const SFollowerPoseComponent&, const SSkeletalMeshComponent& Mesh)
            {
                if (Now - Mesh.LastRenderedTime > kAnimVisibilityGrace)
                {
                    return;
                }

                const ECS::FEntity LeaderEntity = SkeletalUtils::ResolvePoseLeader(Links, Meshes, Context.GetHierarchy(), [&Context](ECS::FEntity Candidate) { return Context.IsValidEntity(Candidate); }, Entity);
                if (LeaderEntity == ECS::NullEntity)
                {
                    return;
                }

                THashMap<ECS::FEntity, FAnimLeaderDemand>& Slot = DemandBySlot[Jobs::GetThreadSlot()];
                if (FAnimLeaderDemand* Demand = Slot.Find(LeaderEntity))
                {
                    Demand->FollowerRenderedTime = Math::Max(Demand->FollowerRenderedTime, Mesh.LastRenderedTime);
                    Demand->DistanceOverRadius   = Math::Min(Demand->DistanceOverRadius, Mesh.LastDistanceOverRadius);
                    Demand->BoneLODTolerance     = Math::Min(Demand->BoneLODTolerance, Mesh.LastBoneLODTolerance);
                }
                else
                {
                    Slot.Add(LeaderEntity, FAnimLeaderDemand{ Mesh.LastRenderedTime, Mesh.LastDistanceOverRadius, Mesh.LastBoneLODTolerance });
                }
            }, 256);

            TakenFromFollowers.Reset();
            for (const THashMap<ECS::FEntity, FAnimLeaderDemand>& Slot : DemandBySlot)
            {
                for (const auto& [LeaderEntity, Demand] : Slot)
                {
                    SSkeletalMeshComponent* Leader = Meshes.template TryGetUntracked<SSkeletalMeshComponent>(LeaderEntity);
                    if (Leader == nullptr)
                    {
                        continue;
                    }

                    Leader->FollowerRenderedTime = Math::Max(Leader->FollowerRenderedTime, Demand.FollowerRenderedTime);

                    // A drawn leader's own stamps are current, and the followers sit on it anyway.
                    if (Now - Leader->LastRenderedTime <= kAnimVisibilityGrace)
                    {
                        continue;
                    }

                    // Zero means full rate and every bone, so the smaller value is always the more detailed one.
                    if (TakenFromFollowers.TryAdd(LeaderEntity))
                    {
                        Leader->LastDistanceOverRadius = Demand.DistanceOverRadius;
                        Leader->LastBoneLODTolerance   = Demand.BoneLODTolerance;
                    }
                    else
                    {
                        Leader->LastDistanceOverRadius = Math::Min(Leader->LastDistanceOverRadius, Demand.DistanceOverRadius);
                        Leader->LastBoneLODTolerance   = Math::Min(Leader->LastBoneLODTolerance, Demand.BoneLODTolerance);
                    }
                }
            }
        }
    }

    // Time advance, VM state and lazy init all mutate these, so they are declared Write, not Read.
    void CAnimationSystem::Configure()
    {
        RequireUpdate(EUpdateStage::PrePhysics);
        RequireUpdate(EUpdateStage::Paused);
        RunsAfter<CKinematicsSystem>();

        // Only the animators, since the mesh, follower and lookup queries match far more than ever animates.
        ExcludeFromHasWork(Meshes, Followers, PoseLinks, LeaderMeshes, SpringLayers);
    }

    void FAnimGraphInputRelinker::OnScriptsReloaded(const Scripting::FScriptReload& Reload)
    {
        RelinkAllGraphs();
    }

    void FAnimGraphInputRelinker::RelinkAllGraphs()
    {
        // A graph without inputs reads only its own parameter block, which no script reload reshapes under it.
        for (TObjectIterator<CAnimationGraph> It; It; ++It)
        {
            CAnimationGraph* Graph = *It;
            if (!Graph->Inputs.IsEmpty() && !Graph->HasAnyFlag(OF_NeedsLoad | OF_Loading | OF_MarkedDestroy))
            {
                Graph->LinkParameters();
            }
        }
    }

    void CAnimationSystem::OnStartup(const SExclusiveContext& Context)
    {
        FAnimGraphInputRelinker::RelinkAllGraphs();
        InputRelinker = MakeUnique<FAnimGraphInputRelinker>();
    }

    void CAnimationSystem::OnTeardown(const SExclusiveContext& Context)
    {
        InputRelinker.Reset();
    }

    // Diagnostic cross-check of the deferred executor against direct single-clip sampling.
    static TConsoleVar<bool> CVarValidateAnimTasks(
        "anim.ValidateTasks",
        false,
        "Re-evaluate single-clip animation recipes directly and compare against the task executor's skinning matrices; logs mismatches.");

    static TConsoleVar<bool> CVarFuseAnimExecute(
        "anim.FuseExecute",
        true,
        "Execute each mesh's pose in the pass that built its recipe, instead of in a separate pass after every recipe is built.");

    // The one switch that answers "is budgeting what I am looking at" without editing a component.
    static TConsoleVar<bool> CVarAnimBudget(
        "anim.Budget",
        true,
        "Throttle animation by distance and visibility: update-rate skipping, low-detail bone LOD, and the "
        "off-screen pose freeze. Off evaluates every skeleton at full rate with every bone, every frame.");

    static TConsoleVar<bool> CVarBoneLOD(
        "anim.BoneLOD",
        true,
        "Animate only the bones whose motion would show at the size the mesh renders, holding the rest at their bind pose.");

    static TConsoleVar<bool> CVarBoneLODLog(
        "anim.BoneLOD.Log",
        false,
        "Log about once a second how many bones the evaluated skeletons animated out of how many they have.");

    // Diagnostic dump of the task recipe each graph-driven mesh records.
    static TConsoleVar<bool> CVarDumpGraphTasks(
        "anim.DumpGraphTasks",
        false,
        "Log every graph-driven mesh's recorded animation task list (types, deps, clips, times, alphas, masks) each frame while enabled.");


    // A parallel update phase records each entity's recipe, then a parallel execute phase runs it.
    namespace AnimationSystemInternal
    {
        // Skipped time stays in PendingAnimTime, so playback speed survives the reduced update rate.
        bool ShouldEvaluateThisFrame(SSkeletalMeshComponent& Mesh, ECS::FEntity Entity, bool bForce)
        {
            if (!Mesh.bUpdateRateOptimization || bForce || !CVarAnimBudget.GetValue())
            {
                Mesh.AnimSkipCounter = -1;
                return true;
            }

            // The gather's metric rather than CSignificanceSystem's, since it sees the real culled bounds.
            const int16 Interval = (int16)Significance::IntervalForDistanceOverRadius(Mesh.LastDistanceOverRadius);

            if (Interval <= 1)
            {
                Mesh.AnimSkipCounter = -1;
                return true;
            }

            if (Mesh.AnimSkipCounter > 0)
            {
                --Mesh.AnimSkipCounter;
                return false;
            }

            if (Mesh.AnimSkipCounter < 0)
            {
                // First reduced-rate frame phases by entity id, then settles into the countdown.
                const int16 Phase = (int16)((Entity).Value % (uint32)Interval);
                if (Phase > 0)
                {
                    Mesh.AnimSkipCounter = Phase - 1;
                    return false;
                }
            }

            Mesh.AnimSkipCounter = Interval - 1;
            return true;
        }

        // Field by field, since FAnimTask has padding the builder never writes and memcmp would read.
        bool SameTask(const FAnimTask& A, const FAnimTask& B)
        {
            const bool bCommon =
                   A.Type == B.Type
                && A.Stage == B.Stage
                && A.DepA == B.DepA
                && A.DepB == B.DepB
                && A.Clip == B.Clip
                && A.Alpha == B.Alpha
                && A.AdditiveSpace == B.AdditiveSpace
                && A.MaskWeights == B.MaskWeights
                && A.Inert == B.Inert
                && A.Dead == B.Dead
                && A.Snapshot == B.Snapshot
                && A.bCapture == B.bCapture
                && A.bApply == B.bApply
                && A.T == B.T
                && A.R == B.R
                && A.S == B.S
                && A.BoneA == B.BoneA
                && A.BoneB == B.BoneB
                && A.BoneC == B.BoneC
                && A.Space == B.Space
                && A.Mode == B.Mode;

            if (!bCommon)
            {
                return false;
            }

            // On a smoothing task these two carry the blend clock, which the executor reads only on frames it captures or applies.
            if (A.Type == EAnimTaskType::Inertialize || A.Type == EAnimTaskType::DeadBlend)
            {
                return (!A.bCapture || A.DeltaTime == B.DeltaTime)
                    && (!A.bApply || A.Time == B.Time);
            }

            return A.Time == B.Time && A.DeltaTime == B.DeltaTime;
        }

        // The executor is a pure function of this list plus the skeleton, so matching recipes match poses.
        bool SameRecipe(const FAnimTaskList& A, const FAnimTaskList& B)
        {
            if (A.OutputTask != B.OutputTask
                || A.Skeleton != B.Skeleton
                || A.bLockRoot != B.bLockRoot
                || A.RootBoneIndex != B.RootBoneIndex
                || A.AnimatedTask != B.AnimatedTask
                || A.ActiveBoneCount != B.ActiveBoneCount
                || A.Tasks.Num() != B.Tasks.Num())
            {
                return false;
            }

            for (int32 i = 0; i < A.Tasks.Num(); ++i)
            {
                if (!SameTask(A.Tasks[i], B.Tasks[i]))
                {
                    return false;
                }
            }
            return true;
        }

        // Skipped frames leave the smoothing history untouched, so reporting one frame of history makes the next capture start from rest.
        void HoldSmoothingHistory(const FAnimTaskList& List)
        {
            for (const FAnimTask& Task : List.Tasks)
            {
                if (Task.Inert != nullptr)
                {
                    Task.Inert->HistoryCount = Math::Min(Task.Inert->HistoryCount, 1);
                }
                if (Task.Dead != nullptr)
                {
                    Task.Dead->HistoryCount = Math::Min(Task.Dead->HistoryCount, 1);
                }
            }
        }

        // Neither it nor anything following it was drawn lately, so a mesh that ticks when rendered keeps the pose it has.
        bool IsPoseHeldOffscreen(const SSkeletalMeshComponent& Mesh, double Now)
        {
            return Mesh.VisibilityBasedAnimTick == EAnimUpdateMode::TickWhenRendered &&
                   (Now - Math::Max(Mesh.LastRenderedTime, Mesh.FollowerRenderedTime)) > kAnimVisibilityGrace &&
                   CVarAnimBudget.GetValue();
        }

        // True as well for one pass after the last override goes, which is what takes it off the pose.
        bool LaysOverrides(const SSkeletalMeshComponent& Mesh)
        {
            return !Mesh.BoneOverrides.IsEmpty() || (Mesh.bLastRecipeValid && Mesh.LastRecipe.AnimatedTask != FAnimTask::NoTask);
        }

        // Frozen time deliberately does NOT accumulate, so an off-screen pose resumes where it left off.
        bool ShouldUpdatePose(SSkeletalMeshComponent& Mesh, ECS::FEntity Entity, float DeltaTime,
                              double Now, bool bForce, float& OutStepTime)
        {
            OutStepTime = 0.0f;

            if (IsPoseHeldOffscreen(Mesh, Now))
            {
                return false;
            }

            Mesh.PendingAnimTime += DeltaTime;
            if (!ShouldEvaluateThisFrame(Mesh, Entity, bForce))
            {
                return false;
            }

            OutStepTime = Mesh.PendingAnimTime;
            Mesh.PendingAnimTime = 0.0f;
            return true;
        }

        // Zero means every bone.
        int32 ResolveActiveBoneCount(const SSkeletalMeshComponent& Mesh, const BoneLOD::FBoneLODLayout& Layout, int32 NumBones)
        {
            if (!CVarAnimBudget.GetValue() || Mesh.LastBoneLODTolerance <= 0.0f)
            {
                return 0;
            }
            const int32 Active = BoneLOD::CountActiveBones(Layout.Errors, NumBones, Mesh.LastBoneLODTolerance, 1);
            return Active < NumBones ? Active : 0;
        }

        struct FBoneLODTally
        {
            std::atomic<int64>  ExecuteCycles{ 0 };
            std::atomic<int64>  Executions{ 0 };
            std::atomic<int64>  Meshes{ 0 };
            std::atomic<int64>  Cut{ 0 };
            std::atomic<int64>  ActiveBones{ 0 };
            std::atomic<int64>  TotalBones{ 0 };
            std::atomic<double> LastReport{ 0.0 };
        };

        FBoneLODTally GBoneLODTally;

        void ReportBoneLOD(int32 Active, int32 NumBones)
        {
            GBoneLODTally.Meshes.fetch_add(1, std::memory_order_relaxed);
            GBoneLODTally.Cut.fetch_add(Active > 0 ? 1 : 0, std::memory_order_relaxed);
            GBoneLODTally.ActiveBones.fetch_add(Active > 0 ? Active : NumBones, std::memory_order_relaxed);
            GBoneLODTally.TotalBones.fetch_add(NumBones, std::memory_order_relaxed);

            constexpr double kReportSeconds = 1.0;
            const double Now = PlatformTime::Seconds();
            double Last = GBoneLODTally.LastReport.load(std::memory_order_relaxed);
            if (Now - Last < kReportSeconds || !GBoneLODTally.LastReport.compare_exchange_strong(Last, Now, std::memory_order_relaxed))
            {
                return;
            }

            const int64 Meshes = GBoneLODTally.Meshes.exchange(0, std::memory_order_relaxed);
            const int64 Cut    = GBoneLODTally.Cut.exchange(0, std::memory_order_relaxed);
            const int64 Bones  = GBoneLODTally.ActiveBones.exchange(0, std::memory_order_relaxed);
            const int64 Total  = GBoneLODTally.TotalBones.exchange(0, std::memory_order_relaxed);
            const int64 Cycles = GBoneLODTally.ExecuteCycles.exchange(0, std::memory_order_relaxed);
            const int64 Runs   = GBoneLODTally.Executions.exchange(0, std::memory_order_relaxed);
            const double ExecuteUs = Runs > 0 ? PlatformTime::ToSeconds((uint64)Cycles) * 1e6 / (double)Runs : 0.0;
            LOG_INFO("[BoneLOD] {} skeleton evaluations, {} cut, {} of {} bones animated ({:.1f}%), {:.2f} us to execute each",
                     Meshes, Cut, Bones, Total, Total > 0 ? 100.0 * (double)Bones / (double)Total : 100.0, ExecuteUs);
        }

        // Evaluates the recipe in the mesh's bone LOD order, kept whatever the distance so pose history never changes layout mid-blend.
        void ApplyBoneLOD(const SSkeletalMeshComponent& Mesh, FSkeletonResource* Skeleton, FAnimTaskList& Tasks)
        {
            const CSkeletalMesh* Asset = Mesh.SkeletalMesh.IsValid() ? Mesh.SkeletalMesh.Get() : nullptr;
            const BoneLOD::FBoneLODLayout* Layout = (CVarBoneLOD.GetValue() && Asset != nullptr) ? Asset->GetBoneLODLayout(Skeleton) : nullptr;
            const int32 NumBones = Skeleton->GetNumBones();
            if (Layout == nullptr)
            {
                if (CVarBoneLODLog.GetValue())
                {
                    ReportBoneLOD(0, NumBones);
                }
                return;
            }

            if (Layout->PoseSkeleton)
            {
                Tasks.Skeleton    = Layout->PoseSkeleton.get();
                Tasks.PoseToAsset = Layout->PoseToAsset.GetData();
                Tasks.AssetToPose = Layout->AssetToPose.GetData();
            }
            Tasks.ActiveBoneCount = ResolveActiveBoneCount(Mesh, *Layout, NumBones);

            if (CVarBoneLODLog.GetValue())
            {
                ReportBoneLOD(Tasks.ActiveBoneCount, NumBones);
            }
        }

        FSkeletonResource* ResolveSkeleton(SSkeletalMeshComponent& Mesh)
        {
            if (!Mesh.SkeletalMesh.IsValid())
            {
                return nullptr;
            }
            CSkeletalMesh* SkelMesh = Mesh.SkeletalMesh.Get();
            if (!SkelMesh->Skeleton.IsValid())
            {
                return nullptr;
            }
            FSkeletonResource* Skeleton = SkelMesh->Skeleton->GetSkeletonResource();
            return (Skeleton != nullptr && Skeleton->GetNumBones() > 0) ? Skeleton : nullptr;
        }

        const FMorphTargetSet* FindMorphTargets(const SSkeletalMeshComponent& Mesh)
        {
            const FMeshResource* Resource = Mesh.SkeletalMesh.IsValid() ? Mesh.SkeletalMesh->TryGetMeshResource() : nullptr;
            return Resource != nullptr && !Resource->Morphs.IsEmpty() ? &Resource->Morphs : nullptr;
        }

        // Adds a curve to the blend shape sharing its name. Next carries the search along, since a clip lists curves in the mesh's own order.
        void AddMorphCurve(const FMorphTargetSet& Morphs, FName Curve, float Value, TVector<float>& Weights, int32& Next)
        {
            const int32 Target = Morphs.Find(Curve, Next);
            if (Target != Constants::kIndexNone)
            {
                if (Weights.IsEmpty())
                {
                    Weights.Init(0.0f, Morphs.Targets.Num());
                }
                Weights[Target] += Value;
                Next = Target + 1;
            }
        }

        void AddClipMorphs(const FMorphTargetSet& Morphs, const CAnimation* Clip, float Time, float Alpha, TVector<float>& Weights)
        {
            int32 Next = 0;
            for (const FAnimationCurve& Curve : Clip->GetCurves())
            {
                AddMorphCurve(Morphs, Curve.Name, Curve.Curve.Evaluate(Time) * Alpha, Weights, Next);
            }
        }

        // Weights Mesh's blend shapes by the curves an animator plays, which is its own or its pose leader's.
        void DriveMorphs(SSkeletalMeshComponent& Mesh, const SSimpleAnimationComponent* Simple, const SAnimationGraphComponent* Graph)
        {
            const FMorphTargetSet* Morphs = FindMorphTargets(Mesh);
            if (Morphs == nullptr)
            {
                return;
            }

            Mesh.AnimatedMorphs.Reset();
            if (Graph != nullptr && Graph->Graph.IsValid())
            {
                int32 Next = 0;
                const TVector<FName>& Names  = Graph->Graph->CurveNames;
                const TVector<float>& Values = Graph->VMState.CurveValues;
                for (int32 i = 0; i < Math::Min(Names.Num(), Values.Num()); ++i)
                {
                    AddMorphCurve(*Morphs, Names[i], Values[i], Mesh.AnimatedMorphs, Next);
                }
            }
            else if (Simple != nullptr && Simple->Animation.IsValid())
            {
                const float Alpha = Simple->GetFadeAlpha();
                AddClipMorphs(*Morphs, Simple->Animation.Get(), Simple->CurrentTime, Alpha, Mesh.AnimatedMorphs);
                if (Alpha < 1.0f)
                {
                    AddClipMorphs(*Morphs, Simple->FadeFrom.Get(), Simple->FadeFromTime, 1.0f - Alpha, Mesh.AnimatedMorphs);
                }
            }
        }

        // One entity's single-clip update, parallel-safe because it touches only this entity.
        void UpdateSimple(SSimpleAnimationComponent& Anim, SSkeletalMeshComponent& Mesh, ECS::FEntity Entity,
                          float DeltaTime, double Now)
        {
            Anim.NotifyEvents.Reset();

            if (!Anim.Animation.IsValid())
            {
                Anim.bAdvancedThisFrame = false;
                return;
            }

            FSkeletonResource* Skeleton = ResolveSkeleton(Mesh);
            if (Skeleton == nullptr)
            {
                Anim.bAdvancedThisFrame = false;
                return;
            }

            if (Anim.ShownSerial != Anim.PlaySerial)
            {
                Anim.ShowRemotePlay(kRemotePlayBlend);
            }
            Anim.ShownClip = Anim.Animation;

            // A clip at rest is recorded again only to lay the overrides over it.
            const bool bAtRest = !Anim.IsAdvancing() && !Anim.bDirty && !Anim.IsFading();
            if (bAtRest && !LaysOverrides(Mesh))
            {
                Anim.bAdvancedThisFrame = false;
                return;
            }

            // A fresh PlayAnimation (bDirty) always evaluates immediately.
            float StepTime = 0.0f;
            if (!ShouldUpdatePose(Mesh, Entity, DeltaTime, Now, Anim.bDirty, StepTime))
            {
                Anim.bAdvancedThisFrame = false;
                return;
            }

            const float Duration = Anim.Animation->GetDuration();

            int32 WholeLoops = 0;

            if (Anim.IsAdvancing())
            {
                // Record the pre-advance time so the notify pass can find crossings.
                Anim.PreviousTime = Anim.CurrentTime;
                Anim.CurrentTime += StepTime * Anim.PlaybackSpeed;

                if (Duration > 0.0f && Anim.CurrentTime >= Duration)
                {
                    if (Anim.bLooping)
                    {
                        WholeLoops = RootMotion::WholeLoopsIn((StepTime * Anim.PlaybackSpeed) / Duration);
                        Anim.CurrentTime = fmodf(Anim.CurrentTime, Duration);
                    }
                    else
                    {
                        Anim.CurrentTime = Duration;
                        Anim.bPlaying    = false;
                        Anim.bFinished   = true;
                        Anim.bReachedEnd = true;
                    }
                }

                Anim.bAdvancedThisFrame = true;
            }
            else
            {
                Anim.PreviousTime       = Anim.CurrentTime;
                Anim.bAdvancedThisFrame = false;
            }

            CAnimation* Asset = Anim.Animation.Get();

            // A stopped clip ends every active notify state so effects never leak.
            if (Asset->HasNotifies())
            {
                if (Anim.bAdvancedThisFrame)
                {
                    AnimEvents::CollectTriggeredNotifies(Asset, Anim.PreviousTime, Anim.CurrentTime,
                                                         Anim.bLooping, 1.0f, Anim.NotifyEvents, WholeLoops);
                }

                const TVector<FAnimationNotifyState>& States = Asset->GetNotifyStates();

                thread_local TVector<int32> NowActive;
                NowActive.Reset();
                if (Anim.bAdvancedThisFrame)
                {
                    for (int32 i = 0; i < States.Num(); ++i)
                    {
                        if (Anim.CurrentTime >= States[i].StartTime && Anim.CurrentTime <= States[i].EndTime)
                        {
                            NowActive.Add(i);
                        }
                    }
                }

                const auto EmitState = [&](int32 StateIdx, EAnimNotifyEventType Type)
                {
                    const FAnimationNotifyState& Authored = States[StateIdx];
                    const float Span = Authored.EndTime - Authored.StartTime;

                    FAnimNotifyEvent& Event = Anim.NotifyEvents.EmplaceGetRef();
                    Event.Name      = Authored.NotifyName;
                    Event.Track     = Authored.NotifyTrack;
                    Event.Type      = Type;
                    Event.Animation = Asset;
                    Event.State     = Authored.Notify.Get();
                    Event.Source    = Asset;
                    Event.Alpha     = Span > 0.0f ? Math::Clamp((Anim.CurrentTime - Authored.StartTime) / Span, 0.0f, 1.0f) : 0.0f;
                };

                for (int32 Idx : NowActive)
                {
                    if (!Algo::Contains(Anim.ActiveNotifyStates, Idx))
                    {
                        EmitState(Idx, EAnimNotifyEventType::Begin);
                    }
                    EmitState(Idx, EAnimNotifyEventType::Tick);
                }
                for (int32 Idx : Anim.ActiveNotifyStates)
                {
                    if (Idx >= 0 && Idx < States.Num() &&
                        !Algo::Contains(NowActive, Idx))
                    {
                        EmitState(Idx, EAnimNotifyEventType::End);
                    }
                }
                Anim.ActiveNotifyStates.Reset();
                Anim.ActiveNotifyStates.Append(NowActive.begin(), NowActive.end());
            }

            const bool bLock = (Anim.RootMotionLock == ERootMotionLockMode::ForceLock) ||
                               (Anim.RootMotionLock == ERootMotionLockMode::FromAsset && Asset->bLockRootMotion);

            // An additive clip's root track is a delta against its base, never entity motion.
            const bool bExtract = !bLock && Asset->bEnableRootMotion && !Asset->IsAdditive();

            // Resolved only when consumed, since a named RootBoneName costs a hash and a random probe.
            const int32 RootIdx = (bLock || bExtract)
                ? RootMotion::ResolveRootBoneIndex(Skeleton, Asset->RootBoneName)
                : Constants::kIndexNone;

            Anim.PendingRootMotion.bHasMotion = false;

            FAnimTaskList& Tasks = Mesh.AnimTasks;
            Tasks.Reset();
            Tasks.Skeleton        = Skeleton;
            ApplyBoneLOD(Mesh, Skeleton, Tasks);

            FAnimTask Sample;
            Sample.Type = EAnimTaskType::SampleClip;
            Sample.Clip = Asset;
            Sample.Time = Anim.CurrentTime;

            if (Asset->IsAdditive())
            {
                // Played on its own, an additive clip shows layered onto the base it was authored against.
                FAnimTask Base;
                if (CAnimation* BaseClip = Asset->GetAdditiveBaseAnimation())
                {
                    Base.Type = EAnimTaskType::SampleClip;
                    Base.Clip = BaseClip;
                    Base.Time = Asset->GetAdditiveBaseTime(Anim.CurrentTime);
                }
                else
                {
                    Base.Type = EAnimTaskType::ReferencePose;
                }

                FAnimTask Apply;
                Apply.Type  = EAnimTaskType::ApplyAdditive;
                Apply.DepA  = Tasks.Add(Base);
                Apply.DepB  = Tasks.Add(Sample);
                Apply.Alpha = 1.0f;
                Tasks.OutputTask = Tasks.Add(Apply);
            }
            else
            {
                Tasks.OutputTask = Tasks.Add(Sample);
            }

            if (Anim.IsFading())
            {
                const float FromDuration = Anim.FadeFrom->GetDuration();
                Anim.FadeElapsed += StepTime;
                Anim.FadeFromTime += StepTime * Anim.PlaybackSpeed;
                if (FromDuration > 0.0f && Anim.FadeFromTime >= FromDuration)
                {
                    Anim.FadeFromTime = Anim.bFadeFromLooping ? fmodf(Anim.FadeFromTime, FromDuration) : FromDuration;
                }

                FAnimTask From;
                From.Type = EAnimTaskType::SampleClip;
                From.Clip = Anim.FadeFrom.Get();
                From.Time = Anim.FadeFromTime;

                FAnimTask Fade;
                Fade.Type  = EAnimTaskType::Blend;
                Fade.DepA  = Tasks.Add(From);
                Fade.DepB  = Tasks.OutputTask;
                Fade.Alpha = Anim.GetFadeAlpha();
                Tasks.OutputTask = Tasks.Add(Fade);
            }
            else if (Anim.FadeFrom.IsValid())
            {
                Anim.FadeFrom = nullptr;
            }

            if (RootIdx != Constants::kIndexNone)
            {
                if (bLock)
                {
                    Tasks.bLockRoot     = true;
                    Tasks.RootBoneIndex = RootIdx;
                }
                else if (bExtract && Anim.bAdvancedThisFrame)
                {
                    // Skipped on seek and stop frames so scrubbing does not teleport the entity.
                    Anim.PendingRootMotion = RootMotion::ExtractRootDelta(
                        Asset, Skeleton, RootIdx, Anim.PreviousTime, Anim.CurrentTime, Anim.bLooping, Duration, WholeLoops);
                    Tasks.bLockRoot     = true;
                    Tasks.RootBoneIndex = RootIdx;
                }
                else if (bAtRest && Mesh.bLastRecipeValid && Mesh.LastRecipe.bLockRoot)
                {
                    // Keeps the root where the clip's last frame left it, or resting would throw the mesh off its entity.
                    Tasks.bLockRoot     = true;
                    Tasks.RootBoneIndex = RootIdx;
                }
            }

            DriveMorphs(Mesh, &Anim, nullptr);
            Anim.bDirty = false;
        }

        // Reads the graph's parameters straight out of the component's own parameter block.
        // Each input's component for this entity, on it or an ancestor, found through the system's declared reads.
        void ResolveGraphInputs(const SSystemContext& Context, ECS::FEntity Entity, const CAnimationGraph& Graph,
                                FDynamicComponentReads& Reads, const uint8** OutBases)
        {
            // An undo can restore Inputs without the structs beside them, so neither list is trusted to cover the other.
            const int32 NumInputs = Math::Min(Math::Min(Graph.InputStructs.Num(), Graph.Inputs.Num()), kMaxAnimGraphInputs);
            for (int32 i = 0; i < NumInputs; ++i)
            {
                OutBases[i] = nullptr;
                const CStruct* Struct = Graph.InputStructs[i];
                const FComponentOps* Ops = Struct != nullptr ? Struct->GetComponentOps() : nullptr;
                if (Ops == nullptr)
                {
                    continue;
                }

                // A type no graph has read yet is declared before the next stage, and reads as its defaults until then.
                const uint32 TypeId = static_cast<uint32>(Ops->TypeId);
                if (!Reads.Declares(TypeId))
                {
                    Reads.Request(TypeId);
                    continue;
                }

                const bool bClimb = Graph.Inputs[i].Lookup == EAnimGraphInputLookup::SelfOrAncestor;
                for (ECS::FEntity At = Entity; !At.IsNull(); At = bClimb ? Context.GetHierarchy().GetParent(At) : ECS::NullEntity)
                {
                    if (const void* Found = Reads.Find(TypeId, At))
                    {
                        OutBases[i] = static_cast<const uint8*>(Found);
                        break;
                    }
                }
            }
        }

        void ApplyParameters(SAnimationGraphComponent& AnimGraph, const CAnimationGraph* Graph, const uint8* const* InputBases)
        {
            const uint8* InstanceBase = static_cast<const uint8*>(AnimGraph.GetParameterMemory());
            FAnimGraphVMState& VMState = AnimGraph.VMState;

            // A source missing from this entity, or a path that stopped resolving, reads as the parameter's default, so a value never goes stale.
            const int32 NumParams = Math::Min(Graph->ParamBindings.Num(), VMState.Parameters.Num());
            for (int32 i = 0; i < NumParams; ++i)
            {
                const FAnimGraphParamBinding& Binding = Graph->ParamBindings[i];
                const uint8* Base = Binding.IsResolved() ? ResolveAnimParamBase(Binding, InstanceBase, InputBases) : nullptr;
                VMState.Parameters[i] = Base != nullptr ? ReadAnimParamScalar(Base, Binding) : Graph->Parameters[i].DefaultValue;
            }

            const int32 NumObjects = Math::Min(Graph->ObjectParamBindings.Num(), VMState.ObjectParameters.Num());
            for (int32 i = 0; i < NumObjects; ++i)
            {
                const FAnimGraphParamBinding& Binding = Graph->ObjectParamBindings[i];
                const uint8* Base = Binding.IsResolved() ? ResolveAnimParamBase(Binding, InstanceBase, InputBases) : nullptr;
                VMState.ObjectParameters[i] = Base != nullptr ? ReadAnimParamObject(Base, Binding) : nullptr;
            }
        }

        void SendNotifyEvents(const ECS::TEventWriter<SAnimNotifyFiredEvent>& Writer, ECS::FEntity Entity, const TVector<FAnimNotifyEvent>& Fired)
        {
            for (const FAnimNotifyEvent& Notify : Fired)
            {
                SAnimNotifyFiredEvent Event;
                Event.Entity = Entity;
                Event.Name   = Notify.Name;
                Event.Track  = Notify.Track;
                Event.Type   = Notify.Type;
                Event.Weight = Notify.Weight;
                Event.Alpha  = Notify.Alpha;
                Writer.Send(Event);
            }
        }

        void SendMontageEvents(const ECS::TEventWriter<SAnimMontageStartedEvent>& Started, const ECS::TEventWriter<SAnimMontageBlendingOutEvent>& BlendingOut,
                               const ECS::TEventWriter<SAnimMontageEndedEvent>& Ended, ECS::FEntity Entity, FAnimMontagePlayer& Montages)
        {
            for (const FAnimMontageTransition& Transition : Montages.Transitions)
            {
                switch (Transition.Type)
                {
                case EAnimMontageTransition::Started:
                    Started.Send(SAnimMontageStartedEvent{ Entity, Transition.Montage });
                    break;
                case EAnimMontageTransition::BlendingOut:
                    BlendingOut.Send(SAnimMontageBlendingOutEvent{ Entity, Transition.Montage, Transition.bInterrupted });
                    break;
                case EAnimMontageTransition::Ended:
                    Ended.Send(SAnimMontageEndedEvent{ Entity, Transition.Montage, Transition.bInterrupted });
                    break;
                }
            }
            Montages.Transitions.Reset();
        }

        // Back on the CPU path, the gather must upload the CPU pose again and the executor must not trust its last recipe.
        void LeaveGpuPose(SSkeletalMeshComponent& Mesh)
        {
            if (Mesh.bGpuPose)
            {
                Mesh.bGpuPose          = false;
                Mesh.bRenderBonesDirty = true;
                Mesh.bLastRecipeValid  = false;
                Mesh.GpuSamples.Reset();
            }
        }

        // A character already on the GPU tier leaves it this much closer than it entered, so one on the boundary does not flip every frame.
        constexpr float kGpuCrowdLeaveFraction = 0.9f;

        // A leader's followers copy its CPU bones, which the GPU tier stops writing, so a leader stays on the CPU.
        bool TakesGpuCrowdTier(const SWorldSettingsState& Settings, const CAnimationGraph& Graph, const FSkeletonResource& Skeleton, const SSkeletalMeshComponent& Mesh,
                               bool bNeedsCpuPose)
        {
            const float MinDistance = Settings.GpuCrowdMinDistanceOverRadius * (Mesh.bGpuPose ? kGpuCrowdLeaveFraction : 1.0f);
            return Settings.bGpuCrowdAnimation
                && Graph.bGpuCrowd
                && !Graph.CrowdPlan.Ops.IsEmpty()
                && Skeleton.GetNumBones() <= Anim::kMaxGpuPoseBones
                && Mesh.LastDistanceOverRadius >= MinDistance
                && Mesh.FollowerRenderedTime < 0.0
                && Mesh.BoneOverrides.IsEmpty()
                && !bNeedsCpuPose;
        }

        // The crowd tier's update, which leaves weighted samples for the GPU, or the update's own tasks when its path has no weighted-sum form.
        void UpdateGpuCrowd(CAnimationSystem& System, const CAnimationGraph& Graph, FSkeletonResource* Skeleton, float StepTime,
                            SAnimationGraphComponent& AnimGraph, SSkeletalMeshComponent& Mesh, FAnimGraphRootMotion& RootMotion,
                            const FAnimGraphSceneContext& SceneContext)
        {
            FAnimCrowdScratch& Scratch = System.CrowdScratch();
            FAnimationGraphVM::BuildRecord(&Graph, Graph.CrowdPlan, Skeleton, StepTime, AnimGraph.VMState, Scratch.Record, &Scratch.Tasks,
                                           RootMotion, &AnimGraph.NotifyEvents, &AnimGraph.Montages, &SceneContext);

            const FAnimTopologyEntry* Entry = &System.CrowdTopology(Graph, Scratch, AnimGraph.VMState);

            if (!Entry->Program.bExpressible)
            {
                LeaveGpuPose(Mesh);
                std::swap(Mesh.AnimTasks, Scratch.Tasks);
                ApplyBoneLOD(Mesh, Skeleton, Mesh.AnimTasks);
                return;
            }

            Anim::EvaluateSampleProgram(Entry->Program, Scratch.Record, Mesh.GpuSamples);
            Mesh.GpuRootLockBone = Scratch.Tasks.bLockRoot ? Scratch.Tasks.RootBoneIndex : Constants::kIndexNone;
            Mesh.GpuSkeleton     = Skeleton;
            Mesh.bGpuPose        = true;
            Mesh.AnimTasks.Reset();

            // Sockets and bone queries evaluate a GPU pose from these samples, and the serial tells them it moved.
            ++Mesh.PoseSerial;
        }

        // One entity's graph update, parallel-safe; pose math happens in the execute phase.
        void UpdateGraph(const SSystemContext& SystemContext, ECS::FEntity Entity,
                         SAnimationGraphComponent& AnimGraph, SSkeletalMeshComponent& Mesh,
                         float DeltaTime, double Now, const FKinematicsState& KinematicsState,
                         CAnimationSystem& System, const SWorldSettingsState& Settings, bool bNeedsCpuPose)
        {
            AnimGraph.NotifyEvents.Reset();
            AnimGraph.PendingRootMotion = FRootMotionDelta();
            DeltaTime = AnimGraph.bPlaying ? DeltaTime * AnimGraph.PlaybackSpeed : 0.0f;

            if (!AnimGraph.Graph.IsValid())
            {
                AnimGraph.Montages.Reset();
                return;
            }

            CAnimationGraph* Graph = AnimGraph.Graph.Get();
            if (!Graph->IsCompiled())
            {
                return;
            }

            FSkeletonResource* Skeleton = ResolveSkeleton(Mesh);
            if (Skeleton == nullptr)
            {
                return;
            }

            // Skipped frames keep the previous pose; the next evaluation consumes the accumulated step.
            float StepTime = 0.0f;
            if (!ShouldUpdatePose(Mesh, Entity, DeltaTime, Now, false, StepTime))
            {
                return;
            }

            // Init VM state first so BuildTasks won't re-init and wipe the written values.
            AnimGraph.EnsureStateInitialized();
            const uint8* InputBases[kMaxAnimGraphInputs] = {};
            ResolveGraphInputs(SystemContext, Entity, *Graph, System.GetGraphInputs(), InputBases);
            ApplyParameters(AnimGraph, Graph, InputBases);

            FAnimGraphRootMotion GraphRootMotion;
            GraphRootMotion.Mode          = AnimGraph.RootMotionLock;
            GraphRootMotion.RootBoneIndex = RootMotion::ResolveRootBoneIndex(Skeleton, FName());

            AnimGraph.Montages.Update(StepTime, &AnimGraph.NotifyEvents);

            // Ground traces are read-only and PrePhysics never overlaps the step, so querying here is safe.
            FAnimGraphSceneContext SceneContext;
            // Read from the kinematics pass, so animation takes no transform access and runs beside the systems that move things.
            if (const FTransform* WorldPose = KinematicsState.FindWorldTransform(Entity))
            {
                const VTransform World = *WorldPose;

                SceneContext.Scene          = SystemContext.GetPhysics();
                SceneContext.BoneTransforms = &Mesh.BoneTransforms;
                SceneContext.World          = World;
                SceneContext.SelfEntity     = Entity;

                // A mesh parented under its character has no body; the capsule it must not trace is the parent's.
                const ECS::FEntity Parent = SystemContext.GetHierarchy().GetParent(Entity);
                if (SceneContext.Scene != nullptr && SceneContext.Scene->GetBodyStatus(Entity) == Physics::EPhysicsBodyStatus::Missing && Parent != ECS::NullEntity)
                {
                    SceneContext.SelfEntity = Parent;
                }

                SceneContext.Velocity = KinematicsState.GetVelocity(Entity);
            }

            if (TakesGpuCrowdTier(Settings, *Graph, *Skeleton, Mesh, bNeedsCpuPose))
            {
                UpdateGpuCrowd(System, *Graph, Skeleton, StepTime, AnimGraph, Mesh, GraphRootMotion, SceneContext);
                DriveMorphs(Mesh, nullptr, &AnimGraph);
                AnimGraph.PendingRootMotion = GraphRootMotion.Delta;
                return;
            }

            LeaveGpuPose(Mesh);
            FAnimationGraphVM::BuildTasks(Graph, Skeleton, StepTime, AnimGraph.VMState, Mesh.AnimTasks,
                                          GraphRootMotion, &AnimGraph.NotifyEvents, &AnimGraph.Montages,
                                          &SceneContext);
            DriveMorphs(Mesh, nullptr, &AnimGraph);
            ApplyBoneLOD(Mesh, Skeleton, Mesh.AnimTasks);

            if (CVarDumpGraphTasks.GetValue())
            {
                static const char* TaskTypeNames[] =
                {
                    "RefPose", "SampleClip", "Blend", "BlendMasked", "MakeAdditive",
                    "ApplyAdditive", "Inertialize", "DeadBlend", "SaveSnapshot", "LoadSnapshot",
                    "BoneTransform", "TwoBoneIK", "FABRIK", "LookAt", "FootIK", "TranslateBone",
                    "SpringChain", "CopyBone",
                };
                static_assert(std::size(TaskTypeNames) == (SIZE_T)EAnimTaskType::CopyBone + 1);

                FString Dump;
                AppendFormat(Dump, "[AnimTasks] entity {} output={}",
                                    (uint32)(Entity).Value, (int32)Mesh.AnimTasks.OutputTask);
                for (int32 t = 0; t < Mesh.AnimTasks.Tasks.Num(); ++t)
                {
                    const FAnimTask& Task = Mesh.AnimTasks.Tasks[t];
                    AppendFormat(Dump, "\n  [{}] {:<13} depA={:<3} depB={:<3} alpha={:.3f}",
                                        (uint32)t, TaskTypeNames[(int32)Task.Type],
                                        (int32)Task.DepA, (int32)Task.DepB, Task.Alpha);
                    if (Task.Type == EAnimTaskType::SampleClip)
                    {
                        AppendFormat(Dump, " clip={} time={:.4f}",
                                            Task.Clip != nullptr ? *Task.Clip->GetName() : "<null>",
                                            Task.Time);
                    }
                    if (Task.MaskWeights != nullptr)
                    {
                        int32 NumWeighted = 0;
                        for (float Weight : *Task.MaskWeights)
                        {
                            NumWeighted += Weight > 0.5f ? 1 : 0;
                        }
                        AppendFormat(Dump, " mask={}/{} bones", NumWeighted, Task.MaskWeights->Num());
                    }
                }
                LOG_INFO("{}", *Dump);
            }

            AnimGraph.PendingRootMotion = GraphRootMotion.Delta;
        }

        // Bone springs laid over a mesh's pose as it is produced, while the pose is still in cache.
        struct FSpringLayer
        {
            SBoneSpringComponent*            Springs = nullptr;
            const FTransform*                World = nullptr;
            const FBoneSpringFrame*          Frame = nullptr;
            TVector<Anim::FBoneSpringDelta>* Scratch = nullptr;

            bool IsActive() const { return Springs != nullptr && Springs->IsActive(); }

            void Apply(const FSkeletonResource* Skeleton, TVector<FMatrix4>& Pose) const
            {
                if (Springs != nullptr && Skeleton != nullptr)
                {
                    Springs->ApplyToPose(*Skeleton, Pose, World, *Frame, *Scratch);
                }
            }
        };

        // The rest pose, for a mesh nothing animates whose bones are moved by hand.
        void RecordRestPose(SSkeletalMeshComponent& Mesh)
        {
            if (FSkeletonResource* Skeleton = ResolveSkeleton(Mesh))
            {
                Mesh.AnimTasks.Reset();
                Mesh.AnimTasks.Skeleton = Skeleton;
                ApplyBoneLOD(Mesh, Skeleton, Mesh.AnimTasks);
                Mesh.AnimTasks.OutputTask = Mesh.AnimTasks.Add(FAnimTask());
            }
        }

        // Each mesh carries at most one recipe, so this runs once per mesh whichever pass produced the recipe.
        void ExecuteMeshRecipe(SSkeletalMeshComponent& Mesh, const FSpringLayer& Springs)
        {
            if (!Mesh.AnimTasks.HasWork())
            {
                return;
            }

            // Chained onto the recipe's output, so an override lands on top of whatever the animation produced.
            const FSkeletonResource* AssetSkeleton = Mesh.BoneOverrides.IsEmpty() ? nullptr : SkeletalUtils::GetSkeleton(Mesh);
            for (const SBoneOverride& Override : Mesh.BoneOverrides)
            {
                const int32 BoneIndex = AssetSkeleton != nullptr ? AssetSkeleton->FindBoneIndex(Override.Bone) : Constants::kIndexNone;
                if (BoneIndex == Constants::kIndexNone)
                {
                    continue;
                }

                FAnimTask Task;
                Task.Type  = EAnimTaskType::BoneTransform;
                Task.DepA  = Mesh.AnimTasks.OutputTask;
                Task.BoneA = (uint16)BoneIndex;
                Task.Space = (uint8)(Override.bComponentSpace ? AnimPose::EBoneSpace::ComponentSpace : AnimPose::EBoneSpace::LocalBone);
                Task.Mode  = (uint8)(Override.bAdditive ? AnimPose::EBoneApplyMode::Add : AnimPose::EBoneApplyMode::Replace);
                Task.T     = Override.Transform.GetLocation();
                Task.R     = Override.Transform.GetRotation();
                Task.S     = Override.Transform.GetScale();
                Task.Alpha = Override.Alpha;
                Mesh.AnimTasks.AnimatedTask = Mesh.AnimTasks.GetAnimatedTask();
                Mesh.AnimTasks.OutputTask   = Mesh.AnimTasks.Add(Task);
            }

            // The same recipe rebuilds the same pose unless something else wrote it, so skipping keeps the serial and the gather still.
            if (Mesh.bLastRecipeValid && !Mesh.bRenderBonesDirty && !Springs.IsActive()
                && SameRecipe(Mesh.AnimTasks, Mesh.LastRecipe))
            {
                HoldSmoothingHistory(Mesh.AnimTasks);
                Mesh.AnimTasks.Reset();
                return;
            }

            // Snapshot single-clip recipes before execution consumes the list (diagnostic).
            CAnimation* ValidateClip = nullptr;
            float  ValidateTime = 0.0f;
            bool   bValidateLock = false;
            int32  ValidateRoot = Constants::kIndexNone;
            // The executor hands back asset order, so the reference samples the asset skeleton.
            FSkeletonResource* ValidateSkeleton = ResolveSkeleton(Mesh);
            if (CVarValidateAnimTasks.GetValue() &&
                Mesh.AnimTasks.Tasks.Num() == 1 &&
                Mesh.AnimTasks.Tasks[0].Type == EAnimTaskType::SampleClip &&
                Mesh.AnimTasks.ActiveBoneCount == 0)
            {
                ValidateClip  = Mesh.AnimTasks.Tasks[0].Clip;
                ValidateTime  = Mesh.AnimTasks.Tasks[0].Time;
                bValidateLock = Mesh.AnimTasks.bLockRoot;
                ValidateRoot  = Mesh.AnimTasks.RootBoneIndex;
            }

            // Armed for at most one component, so this is a null atomic compare for every other mesh.
            FAnimTaskSnapshot* Snapshot = nullptr;
            thread_local FAnimTaskSnapshot CaptureScratch;
            if (Anim::IsTaskCaptureArmed(&Mesh))
            {
                CaptureScratch.Reset();
                Snapshot = &CaptureScratch;
            }

            // Cached before execution, which consumes the list.
            Mesh.LastRecipe        = Mesh.AnimTasks;
            Mesh.bLastRecipeValid  = true;

            // Into scratch, so a pose identical to the one already there can leave the serial alone.
            thread_local TVector<FMatrix4> PoseScratch;
            const uint64 ExecuteStart = CVarBoneLODLog.GetValue() ? PlatformTime::Cycles() : 0;
            const bool bProduced = Anim::ExecuteTaskList(Mesh.AnimTasks, PoseScratch, Snapshot);
            if (ExecuteStart != 0)
            {
                GBoneLODTally.ExecuteCycles.fetch_add((int64)(PlatformTime::Cycles() - ExecuteStart), std::memory_order_relaxed);
                GBoneLODTally.Executions.fetch_add(1, std::memory_order_relaxed);
            }

            if (Snapshot != nullptr)
            {
                Anim::StoreTaskCapture(*Snapshot);
            }

            // Divergence means a playback-logic bug; agreement means the animation data is wrong.
            if (ValidateClip != nullptr && ValidateSkeleton != nullptr)
            {
                thread_local FPose RefPose;
                thread_local TVector<FMatrix4> RefMatrices;
                ValidateClip->SampleLocalPose(ValidateTime, ValidateSkeleton, RefPose);
                if (bValidateLock && ValidateRoot != Constants::kIndexNone)
                {
                    RootMotion::PinRootToBindPose(RefPose, ValidateSkeleton, ValidateRoot);
                }
                AnimPose::ToSkinningMatrices(RefPose, ValidateSkeleton, RefMatrices);

                float MaxDiff = 0.0f;
                int32 WorstBone = Constants::kIndexNone;
                const int32 Num = Math::Min(RefMatrices.Num(), PoseScratch.Num());
                for (int32 b = 0; b < Num; ++b)
                {
                    for (int32 c = 0; c < 4; ++c)
                    {
                        for (int32 r = 0; r < 4; ++r)
                        {
                            const float Diff = Math::Abs(RefMatrices[b][c][r] - PoseScratch[b][c][r]);
                            if (Diff > MaxDiff)
                            {
                                MaxDiff   = Diff;
                                WorstBone = (int32)b;
                            }
                        }
                    }
                }
                if (MaxDiff > 1e-4f || RefMatrices.Num() != PoseScratch.Num())
                {
                    LOG_ERROR("anim.ValidateTasks: executor diverges from direct sampling (max diff {} at bone {}, sizes {}/{})",
                              MaxDiff, WorstBone, PoseScratch.Num(), RefMatrices.Num());
                }
            }

            if (bProduced)
            {
                Springs.Apply(ValidateSkeleton, PoseScratch);
            }

            // Any other writer leaves the serial or the dirty flag moved, so only the animation system's own last pose is ever compared by hash.
            const uint64 PoseHash = bProduced ? Hash::GetHash64(PoseScratch.GetData(), PoseScratch.Num() * sizeof(FMatrix4)) : 0ull;
            const bool bPoseChanged = bProduced
                && (PoseScratch.Num() != Mesh.BoneTransforms.Num()
                || Mesh.bRenderBonesDirty
                || Mesh.PackedPoseSerial != Mesh.PoseSerial
                || PoseHash != Mesh.PoseHash);

            if (bPoseChanged)
            {
                // Streamed rather than swapped, so the scratch stays cached and the component's cold lines are never read for ownership.
                Mesh.BoneTransforms.SetNum(PoseScratch.Num());
                Memory::MemcpyToWriteCombined(Mesh.BoneTransforms.GetData(), PoseScratch.GetData(), PoseScratch.Num() * sizeof(FMatrix4));

                // Packed here while the scratch is in cache, so the gather copies half the bytes and never reads the matrices.
                const uint32 NumBones = (uint32)PoseScratch.Num();
                Mesh.PackedBones.SetNum(IntCastChecked<int32>(static_cast<int64>(NumBones) * 2u));
                SkeletalUtils::PackRenderBones(PoseScratch.GetData(), NumBones, reinterpret_cast<FBoneTransform*>(Mesh.PackedBones.GetData()));

                // A stale external write is superseded by the pose that just replaced it.
                Mesh.bRenderBonesDirty = false;

                ++Mesh.PoseSerial;
                Mesh.PackedPoseSerial = Mesh.PoseSerial;
                Mesh.PoseHash         = PoseHash;
            }
        }
    }

    FAnimTopologyCache& CAnimationSystem::CrowdTopologiesFor(const CAnimationGraph& Graph)
    {
        const auto IsCurrent = [&Graph](const FAnimCrowdGraphCache& Cache)
        {
            return Cache.PlanOps == Graph.CrowdPlan.Ops.GetData() && Cache.PlanCount == Graph.CrowdPlan.Ops.Num();
        };
        {
            const auto Read = CrowdCaches.Read();
            if (const TUniquePtr<FAnimCrowdGraphCache>* Found = Read->ByGraph.Find(&Graph); Found != nullptr && IsCurrent(**Found))
            {
                return (*Found)->Topologies;
            }
        }

        auto Write = CrowdCaches.Write();
        TUniquePtr<FAnimCrowdGraphCache>& Slot = Write->ByGraph.FindOrAdd(&Graph);
        if (!Slot.IsValid() || !IsCurrent(*Slot))
        {
            if (Slot.IsValid())
            {
                Write->Retired.Add(Move(Slot));
            }
            Slot = MakeUnique<FAnimCrowdGraphCache>();
            Slot->PlanOps   = Graph.CrowdPlan.Ops.GetData();
            Slot->PlanCount = Graph.CrowdPlan.Ops.Num();
        }
        return Slot->Topologies;
    }

    const FAnimTopologyEntry& CAnimationSystem::CrowdTopology(const CAnimationGraph& Graph, FAnimCrowdScratch& Scratch, const FAnimGraphVMState& State)
    {
        const FAnimPlanOp* PlanOps = Graph.CrowdPlan.Ops.GetData();
        const int32 PlanCount = Graph.CrowdPlan.Ops.Num();
        if (Scratch.SeenGraph != &Graph || Scratch.SeenPlanOps != PlanOps || Scratch.SeenPlanCount != PlanCount)
        {
            Scratch.SeenTopologies = &CrowdTopologiesFor(Graph);
            Scratch.SeenGraph      = &Graph;
            Scratch.SeenPlanOps    = PlanOps;
            Scratch.SeenPlanCount  = PlanCount;
        }

        // Keyed by cache as well, so a worker moving between graphs keeps both graphs' entries.
        const uint64 Key = Scratch.Record.TopologyKey;
        const uint64 SeenKey = Key ^ Containers::MixHash64((uint64)(uintptr_t)Scratch.SeenTopologies);
        if (const FAnimTopologyEntry* const* Seen = Scratch.SeenEntries.Find(SeenKey))
        {
            return **Seen;
        }

        FAnimTopologyCache& Topologies = *Scratch.SeenTopologies;
        const FAnimTopologyEntry* Entry = Topologies.Find(Key);
        if (Entry == nullptr)
        {
            Entry = &Topologies.FindOrAdd(Key, Scratch.Tasks, State);
        }
        Scratch.SeenEntries.FindOrAdd(SeenKey) = Entry;
        return *Entry;
    }

    bool CAnimationSystem::HasWork(const SSystemContext& Context)
    {
        using namespace AnimationSystemInternal;

        if (Super::HasWork(Context))
        {
            return true;
        }

        // Only a world without a single animator gets here, where overrides alone may still pose a mesh.
        for (ECS::FEntity Entity : Meshes.View())
        {
            if (LaysOverrides(*Meshes.TryGetUntracked<SSkeletalMeshComponent>(Entity)))
            {
                return true;
            }
        }
        return false;
    }

    void CAnimationSystem::OnUpdate(const SSystemContext& Context)
    {
        using namespace AnimationSystemInternal;

        const auto GraphView = GraphAnimators.View();

        const bool bHasSimple   = !SimpleAnimators.IsEmpty();
        const bool bHasGraph    = !GraphView.IsEmpty();
        const bool bHasFollower = !Followers.IsEmpty();

        if (Meshes.IsEmpty())
        {
            return;
        }

        const FKinematicsState& SharedKinematics = *KinematicsState;

        // A paused game holds its poses, while editor worlds run this stage to preview animation unless the world turned that off.
        const bool bEditor = Context.GetWorldType() == EWorldType::Editor;
        const bool   bPreviewing = bEditor && WorldSettings->bAnimatesWhilePaused;
        const bool   bFrozen     = Context.GetUpdateStage() == EUpdateStage::Paused && !bPreviewing;
        const float  DeltaTime   = bFrozen ? 0.0f : Context.GetDeltaTime();
        const double Now         = Context.GetTime();

        // Relaxed throughout, since each ParallelFor returns before the read and is the ordering edge.
        std::atomic<bool> bAnyRootMotion{ false };

        if (bHasFollower)
        {
            RaiseLeaderDemand(Context, Followers, PoseLinks, LeaderMeshes, LeaderDemandBySlot, TakenFromFollowers, Now);
        }

        NotifyQueue.Prepare();
        const bool bNotifyReaders = NotifyFired.HasReaders();

        // No worker holds a cache between updates, so caches a recompile replaced go here, along with every worker's view into them.
        {
            auto Caches = CrowdCaches.Write();
            if (!Caches->Retired.IsEmpty())
            {
                for (FAnimCrowdScratch& Worker : CrowdScratchBySlot)
                {
                    Worker.SeenGraph = nullptr;
                    Worker.SeenEntries.Reset();
                }
                Caches->Retired.Reset();
            }
        }
        if (CrowdScratchBySlot.Num() < (int32)Jobs::GetNumThreadSlots())
        {
            CrowdScratchBySlot.SetNum((int32)Jobs::GetNumThreadSlots());
        }

        const bool bFuseExecute = CVarFuseAnimExecute.GetValue();

        if (SpringScratchBySlot.Num() < (int32)Jobs::GetNumThreadSlots())
        {
            SpringScratchBySlot.SetNum((int32)Jobs::GetNumThreadSlots());
        }
        const bool bHasSprings = !SpringLayers.IsEmpty();
        const FBoneSpringFrame SpringFrame{ WorldSettings->Gravity, Now, DeltaTime <= 0.0f };
        const auto SpringLayerFor = [&](ECS::FEntity Entity)
        {
            FSpringLayer Layer;
            Layer.Springs = bHasSprings ? SpringLayers.TryGetUntracked<SBoneSpringComponent>(Entity) : nullptr;
            if (Layer.Springs != nullptr)
            {
                Layer.World   = SharedKinematics.FindWorldTransform(Entity);
                Layer.Frame   = &SpringFrame;
                Layer.Scratch = &SpringScratchBySlot[Jobs::GetThreadSlot()];
            }
            return Layer;
        };

        // Each pass depends on the one before it, so the graph pass runs after the simple pass and a dual-component entity resolves the same way.
        if (bHasSimple)
        {
            SimpleAnimators.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<SSimpleAnimationComponent> AnimMut, ECS::TMut<SSkeletalMeshComponent> MeshMut)
            {
                // Pose and LOD state is runtime bookkeeping with its own upload path, so it never reads as a Changed mesh.
                SSkeletalMeshComponent& Mesh = MeshMut.BypassChangeDetection();
                // Its clock runs every frame, so only starting and stopping count as a change to it.
                SSimpleAnimationComponent& Anim = AnimMut.BypassChangeDetection();
                const bool bWasPlaying = Anim.bPlaying;
                UpdateSimple(Anim, Mesh, Entity, DeltaTime, Now);
                if (Anim.bPlaying != bWasPlaying)
                {
                    (void)AnimMut.GetMut();
                }
                if (bFuseExecute && !GraphView.Contains(Entity))
                {
                    ExecuteMeshRecipe(Mesh, SpringLayerFor(Entity));
                }

                if (!Anim.NotifyEvents.IsEmpty())
                {
                    NotifyQueue.Record(Entity, EAnimNotifyPass::Simple, Anim.NotifyEvents);
                    if (bNotifyReaders)
                    {
                        SendNotifyEvents(NotifyFired, Entity, Anim.NotifyEvents);
                    }
                }

                // Recording that ANY entity produced root motion lets the serial apply skip its sweep.
                if (Anim.PendingRootMotion.bHasMotion)
                {
                    bAnyRootMotion.store(true, std::memory_order_relaxed);
                }
            }, 16);
        }

        if (bHasGraph)
        {
            GraphAnimators.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<SAnimationGraphComponent> AnimGraphMut, ECS::TMut<SSkeletalMeshComponent> MeshMut)
            {
                SSkeletalMeshComponent& Mesh = MeshMut.BypassChangeDetection();
                SAnimationGraphComponent& AnimGraph = AnimGraphMut.BypassChangeDetection();
                const bool bWasPlaying = AnimGraph.bPlaying;
                const FSpringLayer Springs = SpringLayerFor(Entity);
                UpdateGraph(Context, Entity, AnimGraph, Mesh, DeltaTime, Now, SharedKinematics, *this, *WorldSettings, Springs.IsActive());
                if (AnimGraph.bPlaying != bWasPlaying)
                {
                    (void)AnimGraphMut.GetMut();
                }
                SendMontageEvents(MontageStarted, MontageBlendingOut, MontageEnded, Entity, AnimGraph.Montages);

                // Run while this mesh is hot, instead of after a barrier that waits for every graph.
                if (bFuseExecute)
                {
                    ExecuteMeshRecipe(Mesh, Springs);
                }

                if (!AnimGraph.NotifyEvents.IsEmpty())
                {
                    NotifyQueue.Record(Entity, EAnimNotifyPass::Graph, AnimGraph.NotifyEvents);
                    if (bNotifyReaders)
                    {
                        SendNotifyEvents(NotifyFired, Entity, AnimGraph.NotifyEvents);
                    }
                }

                if (AnimGraph.PendingRootMotion.bHasMotion)
                {
                    bAnyRootMotion.store(true, std::memory_order_relaxed);
                }
            }, 16);
        }

        // Whether a clip, a graph or a leader decides this mesh's pose, even on a frame that leaves it alone.
        const auto IsAnimated = [&](ECS::FEntity Entity)
        {
            const SSimpleAnimationComponent* Simple = SimpleAnimators.TryGetUntracked<SSimpleAnimationComponent>(Entity);
            return (Simple != nullptr && Simple->Animation.IsValid()) || GraphView.Contains(Entity) || Followers.Contains(Entity);
        };

        // Each mesh has at most one recipe, so no entity is touched twice by the execute pass.
        Meshes.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<SSkeletalMeshComponent> MeshMut)
        {
            SSkeletalMeshComponent& Mesh = MeshMut.BypassChangeDetection();
            if (!Mesh.AnimTasks.HasWork() && LaysOverrides(Mesh) && !IsAnimated(Entity) && !IsPoseHeldOffscreen(Mesh, Now))
            {
                RecordRestPose(Mesh);
            }
            if (Mesh.AnimTasks.HasWork())
            {
                ExecuteMeshRecipe(Mesh, SpringLayerFor(Entity));
            }
        }, 16);

        // Copying is its own pass so every leader finishes before any follower reads one.
        if (bHasFollower)
        {
            Followers.ParallelForEach([&](ECS::FEntity Entity, ECS::TMut<SFollowerPoseComponent> FollowerMut, ECS::TMut<SSkeletalMeshComponent> MeshMut)
            {
                // An unseen follower keeps its last copy and its borrowed slice, which still draws the leader's live pose into any shadow.
                if (FollowerMut.Get().CopiedLeader != ECS::NullEntity && IsPoseHeldOffscreen(MeshMut.Get(), Now))
                {
                    return;
                }

                SSkeletalMeshComponent& Mesh = MeshMut.BypassChangeDetection();
                SFollowerPoseComponent& Follower = FollowerMut.GetMut();
                Follower.bSharesLeaderPose = false;

                const ECS::FEntity LeaderEntity = SkeletalUtils::ResolvePoseLeader(PoseLinks, LeaderMeshes, Context.GetHierarchy(), [&Context](ECS::FEntity Candidate) { return Context.IsValidEntity(Candidate); }, Entity);
                if (LeaderEntity == ECS::NullEntity)
                {
                    return;
                }

                const SSkeletalMeshComponent* LeaderMesh = LeaderMeshes.TryGetUntracked<SSkeletalMeshComponent>(LeaderEntity);
                if (LeaderMesh == nullptr || LeaderMesh->BoneTransforms.IsEmpty())
                {
                    return;
                }

                // A face following a body smiles by the body's clip, whichever of the two the curves were made for.
                DriveMorphs(Mesh, SimpleAnimators.TryGetUntracked<SSimpleAnimationComponent>(LeaderEntity),
                            GraphAnimators.TryGetUntracked<SAnimationGraphComponent>(LeaderEntity));

                CSkeleton* LeaderSkeletonAsset   = SkeletalUtils::GetSkeletonAsset(*LeaderMesh);
                CSkeleton* FollowerSkeletonAsset = SkeletalUtils::GetSkeletonAsset(Mesh);
                if (LeaderSkeletonAsset == nullptr || FollowerSkeletonAsset == nullptr)
                {
                    return;
                }

                const FSkeletonResource* LeaderSkeleton   = LeaderSkeletonAsset->GetSkeletonResource();
                const FSkeletonResource* FollowerSkeleton = FollowerSkeletonAsset->GetSkeletonResource();
                if (LeaderSkeleton == nullptr || FollowerSkeleton == nullptr)
                {
                    return;
                }

                // A follower with its own springs swings its own copy, so it neither keeps nor shares the leader's.
                const FSpringLayer Springs = SpringLayerFor(Entity);
                const bool bSprung = Springs.IsActive();

                // Same leader, same skeletons and an unmoved pose, so the copy already on this mesh still stands.
                if (!bSprung && Follower.CopiedLeader == LeaderEntity && Follower.LastLeaderPoseSerial == LeaderMesh->PoseSerial &&
                    Follower.MappedLeaderSkeleton == LeaderSkeleton && Follower.MappedFollowerSkeleton == FollowerSkeleton &&
                    !Mesh.BoneTransforms.IsEmpty())
                {
                    Follower.bSharesLeaderPose = LeaderSkeleton == FollowerSkeleton;
                    return;
                }

                // One skeleton behind both meshes is the common case, and it is a straight copy.
                if (LeaderSkeleton == FollowerSkeleton)
                {
                    Mesh.BoneTransforms = LeaderMesh->BoneTransforms;
                    Follower.MappedLeaderSkeleton   = LeaderSkeleton;
                    Follower.MappedFollowerSkeleton = FollowerSkeleton;
                    Follower.bSharesLeaderPose      = !bSprung;
                }
                else
                {
                    if (Follower.MappedLeaderSkeleton != LeaderSkeleton ||
                        Follower.MappedFollowerSkeleton != FollowerSkeleton ||
                        static_cast<size_t>(Follower.BoneMap.Num()) != (SIZE_T)FollowerSkeleton->GetNumBones())
                    {
                        BuildFollowerBoneMap(Follower, *LeaderSkeleton, *FollowerSkeleton);
                    }

                    const int32 NumFollowerBones = FollowerSkeleton->GetNumBones();
                    const int32 NumLeaderMatrices = LeaderMesh->BoneTransforms.Num();
                    Mesh.BoneTransforms.SetNum(NumFollowerBones);

                    for (int32 Bone = 0; Bone < NumFollowerBones; ++Bone)
                    {
                        const int32 LeaderBone = Follower.BoneMap[Bone];

                        // An unmatched bone resolves to its own bind pose, which skins as the identity.
                        Mesh.BoneTransforms[Bone] = (LeaderBone >= 0 && LeaderBone < NumLeaderMatrices)
                            ? LeaderMesh->BoneTransforms[LeaderBone] * Follower.BindFixups[Bone]
                            : FMatrix4(1.0f);
                    }
                }

                if (bSprung)
                {
                    Springs.Apply(FollowerSkeleton, Mesh.BoneTransforms);
                }

                Follower.CopiedLeader = LeaderEntity;
                Mesh.bRenderBonesDirty = false;
                Follower.LastLeaderPoseSerial = LeaderMesh->PoseSerial;
                ++Mesh.PoseSerial;
            }, 16);
        }

        // Handlers run user code that may touch any component, so they wait for the flush after this batch.
        NotifyQueue.Submit(Context);

        // Nothing moved, so everything below is dead work.
        if (!bAnyRootMotion.load(std::memory_order_relaxed))
        {
            return;
        }

        // Patched at the flush, so this system only reads transforms and runs beside the other transform readers.
        const auto ApplyRootMotion = [&](ECS::FEntity Entity, FRootMotionDelta& Delta)
        {
            if (!Delta.bHasMotion)
            {
                return;
            }
            Delta.bHasMotion = false;

            // Root-motion branches stay tagged on paused frames, and an identity delta must not dirty.
            if (Math::LengthSquared(Delta.Translation) < 1e-12f && Math::Abs(Delta.Rotation.w) > 0.9999995f)
            {
                return;
            }

            FTransform DeltaTransform;
            DeltaTransform.SetLocation(Delta.Translation);
            DeltaTransform.SetRotation(Delta.Rotation);
            DeltaTransform.SetScale(FVector3(1.0f));
            Context.Patch<STransformComponent>(Entity, [DeltaTransform](STransformComponent& Transform)
            {
                Transform.SetTransform(Transform.Transform * DeltaTransform);
            });
        };

        if (bHasSimple)
        {
            SimpleAnimators.ForEach([&](ECS::FEntity Entity, ECS::TMut<SSimpleAnimationComponent> AnimMut, ECS::TMut<SSkeletalMeshComponent>)
            {
                SSimpleAnimationComponent& Anim = AnimMut.BypassChangeDetection();
                ApplyRootMotion(Entity, Anim.PendingRootMotion);
            });
        }

        if (bHasGraph)
        {
            GraphAnimators.ForEach([&](ECS::FEntity Entity, ECS::TMut<SAnimationGraphComponent> AnimGraphMut, ECS::TMut<SSkeletalMeshComponent>)
            {
                SAnimationGraphComponent& AnimGraph = AnimGraphMut.BypassChangeDetection();
                ApplyRootMotion(Entity, AnimGraph.PendingRootMotion);
            });
        }
    }
}
