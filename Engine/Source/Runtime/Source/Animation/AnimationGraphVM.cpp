#include "RuntimePCH.h"
#include "Core/Object/Cast.h"
#include "AnimationGraphVM.h"
#include "AnimGraphPlan.h"
#include "Animation/TaskSystem/AnimTaskRecord.h"

#include "Animation/AnimMontage.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Assets/AssetTypes/Animation/BlendSpace/BlendSpace.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Memory/Memcpy.h"
#include "Physics/PhysicsScene.h"
#include "Physics/Ray/RayCast.h"
#include "Renderer/MeshData.h"
#include "Log/Log.h"
#include "Renderer/SkeletonResource.h"

namespace Lumina
{
    float ApplyAlphaEasing(EAnimAlphaEasing Easing, float Alpha)
    {
        const float T = Math::Clamp(Alpha, 0.0f, 1.0f);

        // Mirrored halves, so an InOut curve is its In curve for the first half and its Out for the second.
        auto InOut = [T](auto In, auto Out)
        {
            return (T < 0.5f) ? 0.5f * In(T * 2.0f) : 0.5f + 0.5f * Out(T * 2.0f - 1.0f);
        };

        auto PowIn  = [](float X, int32 Power)
        {
            float Result = X;
            for (int32 i = 1; i < Power; ++i) { Result *= X; }
            return Result;
        };
        auto PowOut = [PowIn](float X, int32 Power)
        {
            const float Inv = 1.0f - X;
            return 1.0f - PowIn(Inv, Power);
        };

        switch (Easing)
        {
        case EAnimAlphaEasing::Linear:          return T;
        case EAnimAlphaEasing::SmoothStep:      return T * T * (3.0f - 2.0f * T);

        case EAnimAlphaEasing::QuadraticIn:     return PowIn(T, 2);
        case EAnimAlphaEasing::QuadraticOut:    return PowOut(T, 2);
        case EAnimAlphaEasing::QuadraticInOut:  return InOut([&](float X) { return PowIn(X, 2); }, [&](float X) { return PowOut(X, 2); });

        case EAnimAlphaEasing::CubicIn:         return PowIn(T, 3);
        case EAnimAlphaEasing::CubicOut:        return PowOut(T, 3);
        case EAnimAlphaEasing::CubicInOut:      return InOut([&](float X) { return PowIn(X, 3); }, [&](float X) { return PowOut(X, 3); });

        case EAnimAlphaEasing::QuarticIn:       return PowIn(T, 4);
        case EAnimAlphaEasing::QuarticOut:      return PowOut(T, 4);
        case EAnimAlphaEasing::QuarticInOut:    return InOut([&](float X) { return PowIn(X, 4); }, [&](float X) { return PowOut(X, 4); });

        case EAnimAlphaEasing::QuinticIn:       return PowIn(T, 5);
        case EAnimAlphaEasing::QuinticOut:      return PowOut(T, 5);
        case EAnimAlphaEasing::QuinticInOut:    return InOut([&](float X) { return PowIn(X, 5); }, [&](float X) { return PowOut(X, 5); });

        case EAnimAlphaEasing::SinusoidalIn:    return 1.0f - Math::Cos(T * Math::HalfPi<float>());
        case EAnimAlphaEasing::SinusoidalOut:   return Math::Sin(T * Math::HalfPi<float>());
        case EAnimAlphaEasing::SinusoidalInOut: return 0.5f * (1.0f - Math::Cos(T * Math::Pi<float>()));

        // Normalized so the curve still spans exactly 0 to 1 rather than starting slightly above zero.
        case EAnimAlphaEasing::ExponentialIn:   return (T <= 0.0f) ? 0.0f : Math::Pow(2.0f, 10.0f * (T - 1.0f));
        case EAnimAlphaEasing::ExponentialOut:  return (T >= 1.0f) ? 1.0f : 1.0f - Math::Pow(2.0f, -10.0f * T);
        case EAnimAlphaEasing::ExponentialInOut:
            if (T <= 0.0f) { return 0.0f; }
            if (T >= 1.0f) { return 1.0f; }
            return (T < 0.5f) ? 0.5f * Math::Pow(2.0f, 20.0f * T - 10.0f)
                              : 1.0f - 0.5f * Math::Pow(2.0f, -20.0f * T + 10.0f);

        case EAnimAlphaEasing::CircularIn:      return 1.0f - Math::Sqrt(Math::Max(0.0f, 1.0f - T * T));
        case EAnimAlphaEasing::CircularOut:     return Math::Sqrt(Math::Max(0.0f, 1.0f - (T - 1.0f) * (T - 1.0f)));
        case EAnimAlphaEasing::CircularInOut:
            return (T < 0.5f) ? 0.5f * (1.0f - Math::Sqrt(Math::Max(0.0f, 1.0f - 4.0f * T * T)))
                              : 0.5f * (Math::Sqrt(Math::Max(0.0f, 1.0f - (2.0f * T - 2.0f) * (2.0f * T - 2.0f))) + 1.0f);
        }

        return T;
    }

    // Discriminates a stale compiled constant from a clock-advance bug.
    static TConsoleVar<bool> CVarDumpGraphClocks(
        "anim.DumpGraphClocks",
        false,
        "Log every animation graph AdvanceClock execution (state slot, speed register and value, resulting clock) each frame while enabled.");

    namespace Detail
    {
        // Hands a decoded op's operands back in the order the bytecode stored them, integers from the op and floats from the plan.
        struct FPlanOperands
        {
            const FAnimPlanOp* Op = nullptr;
            const float* Immediates = nullptr;
            int32 NextOperand = 0;

            template <typename T>
            FORCEINLINE T Read()
            {
                if constexpr (std::is_same_v<T, float> || std::is_same_v<T, FVector3> || std::is_same_v<T, FQuat>)
                {
                    T Value;
                    Memory::Memcpy(&Value, Immediates, sizeof(T));
                    Immediates += sizeof(T) / sizeof(float);
                    return Value;
                }
                else
                {
                    return (T)Op->U[NextOperand++];
                }
            }
        };

        // What a transition's terms can read beyond the parameter block, gathered once per machine.
        struct FTransitionContext
        {
            float TimeInState = 0.0f;
            const float* Curves = nullptr;
            SIZE_T NumCurves = 0;
            float ClipFinished = 0.0f;
        };

        static FORCEINLINE bool CompareValues(EAnimTransitionCompare Compare, float Value, float Against)
        {
            switch (Compare)
            {
            case EAnimTransitionCompare::Greater:      return Value >  Against;
            case EAnimTransitionCompare::GreaterEqual: return Value >= Against;
            case EAnimTransitionCompare::Less:         return Value <  Against;
            case EAnimTransitionCompare::LessEqual:    return Value <= Against;
            case EAnimTransitionCompare::Equal:        return Value == Against;
            case EAnimTransitionCompare::NotEqual:     return Value != Against;
            }
            return false;
        }

        static FORCEINLINE bool EvalTransitionTerm(const FAnimGraphTransitionTerm& Term,
                                                   const CAnimationGraph* Graph,
                                                   const TVector<float>& Parameters,
                                                   const FTransitionContext& Context)
        {
            float Value = 0.0f;

            switch (Term.ConditionSource)
            {
            case EAnimTransitionSource::TimeInState:
                Value = Context.TimeInState;
                break;

            case EAnimTransitionSource::ClipFinished:
                Value = Context.ClipFinished;
                break;

            case EAnimTransitionSource::Curve:
            case EAnimTransitionSource::Parameter:
            {
                // No name is authored as unconditional, so the compare never runs against a stand-in 0.
                if (Term.Name.IsNone())
                {
                    return true;
                }

                const bool bCurve = Term.ConditionSource == EAnimTransitionSource::Curve;

                // Resolved at load/compile; the fallback covers graphs built outside those paths.
                int32 Index = Term.CachedIndex;
                if (Index == FAnimGraphTransitionTerm::Unresolved)
                {
                    Index = bCurve ? Graph->FindCurveIndex(Term.Name) : Graph->FindParameterIndex(Term.Name);
                }

                // A name that resolves to nothing holds the edge shut rather than comparing against 0.
                if (Index < 0)
                {
                    return false;
                }

                if (bCurve)
                {
                    if (Context.Curves == nullptr || (SIZE_T)Index >= Context.NumCurves)
                    {
                        return false;
                    }
                    Value = Context.Curves[Index];
                }
                else
                {
                    if (Index >= Parameters.Num())
                    {
                        return false;
                    }
                    Value = Parameters[Index];
                }
                break;
            }
            }

            return CompareValues(Term.Compare, Value, Term.CompareValue);
        }

        static FORCEINLINE bool EvalTransitionCondition(const FAnimGraphTransition& Transition,
                                                        const CAnimationGraph* Graph,
                                                        const TVector<float>& Parameters,
                                                        const FTransitionContext& Context)
        {
            // An edge with no terms is the unconditional one, taken the moment its source is active.
            for (const FAnimGraphTransitionTerm& Term : Transition.Terms)
            {
                const bool bPassed = EvalTransitionTerm(Term, Graph, Parameters, Context);
                if (bPassed != Transition.bRequireAll)
                {
                    return bPassed;
                }
            }

            return Transition.bRequireAll;
        }

        template <typename TEnum>
        static FORCEINLINE TEnum ReadEnumReg(const float* Scalars, SIZE_T NumScalar, uint16 Reg, int32 MaxValue)
        {
            const float Value = Reg < NumScalar ? Scalars[Reg] : 0.0f;
            const int32 Index = Math::Clamp((int32)Math::Round(Value), 0, MaxValue);
            return (TEnum)Index;
        }

        static FORCEINLINE float ApplyScalarOp(EAnimScalarOp Op, float A, float B)
        {
            switch (Op)
            {
            case EAnimScalarOp::Add:      return A + B;
            case EAnimScalarOp::Sub:      return A - B;
            case EAnimScalarOp::Mul:      return A * B;
            case EAnimScalarOp::Div:      return B != 0.0f ? A / B : 0.0f;
            case EAnimScalarOp::Min:      return Math::Min(A, B);
            case EAnimScalarOp::Max:      return Math::Max(A, B);
            case EAnimScalarOp::Clamp01:  return Math::Clamp(A, 0.0f, 1.0f);
            case EAnimScalarOp::OneMinus: return 1.0f - A;
            case EAnimScalarOp::Abs:      return Math::Abs(A);
            case EAnimScalarOp::Sin:      return Math::Sin(A);
            case EAnimScalarOp::Cos:      return Math::Cos(A);
            case EAnimScalarOp::Mod:      return B != 0.0f ? fmodf(A, B) : 0.0f;
            case EAnimScalarOp::Pow:      return Math::Pow(A, B);
            case EAnimScalarOp::Atan2:    return Math::Atan2(A, B);
            case EAnimScalarOp::Less:     return A < B ? 1.0f : 0.0f;
            case EAnimScalarOp::Greater:  return A > B ? 1.0f : 0.0f;
            case EAnimScalarOp::Floor:    return Math::Floor(A);
            case EAnimScalarOp::Ceil:     return Math::Ceil(A);
            case EAnimScalarOp::Frac:     return Math::Fract(A);
            case EAnimScalarOp::Sqrt:     return Math::Sqrt(Math::Max(A, 0.0f));
            case EAnimScalarOp::Negate:   return -A;
            case EAnimScalarOp::Sign:     return Math::Sign(A);
            }
            return 0.0f;
        }
    }

    void FAnimationGraphVM::InitState(const CAnimationGraph* Graph, FAnimGraphVMState& State)
    {
        if (Graph == nullptr)
        {
            State = FAnimGraphVMState();
            return;
        }

        State.ScalarRegisters.Reset();
        if (State.bPersistentRegisters)
        {
            State.ScalarRegisters.Init(0.0f, Graph->NumScalarRegisters);
        }
        State.StateSlots.Init(0.0f, Graph->NumStateSlots);

        State.Parameters.SetNum(Graph->Parameters.Num());
        for (int32 i = 0; i < Graph->Parameters.Num(); ++i)
        {
            State.Parameters[i] = Graph->Parameters[i].DefaultValue;
        }

        // Seed non-zero slot values (entry state index, From = -1); zeroed slots are already correct.
        const int32 NumSlots = State.StateSlots.Num();
        for (const FAnimGraphStateMachine& SM : Graph->StateMachines)
        {
            if (SM.CurrentStateSlot < NumSlots)
            {
                State.StateSlots[SM.CurrentStateSlot] = (float)SM.EntryState;
            }
            if (SM.FromStateSlot < NumSlots)
            {
                State.StateSlots[SM.FromStateSlot] = -1.0f;
            }
        }

        // One inertialization record per state machine (transition smoothing; rebuilt each init).
        State.Inertializers.Init(FAnimInertializer(), Graph->StateMachines.Num());
        State.NodeInertializers.Init(FAnimInertializer(), Graph->NumInertializerNodes);
        State.PoseSnapshots.Init(FPose(), Graph->PoseSnapshotNames.Num());
        State.DeadBlends.Init(FAnimDeadBlend(), Graph->NumDeadBlendNodes);
        State.SpringChains.Init(AnimPose::FSpringChain(), Graph->NumSpringChainNodes);

        State.SyncGroups.Init(FAnimSyncGroup(), Graph->NumSyncGroups);
        State.CurveValues.Init(0.0f, Graph->CurveNames.Num());
        State.UpdateSerial = 0;

        // Defaults live on the graph's parameter struct, which the update pull reads every frame.
        State.ObjectParameters.Init(nullptr, Graph->ObjectParameters.Num());

        State.SourceGraph  = Graph;
        State.bInitialized = true;
    }

    namespace
    {
        using RootMotion::WholeLoopsIn;

        // Per-call scratch that forgets everything between calls without touching it, by stamping each entry with the call that wrote it.
        template<typename T>
        struct TCallScratch
        {
            TVector<T>      Entries;
            TVector<uint32> Stamps;
            uint32          Stamp = 0;
            T               DefaultEntry{};

            void BeginCall(SIZE_T Count)
            {
                if (static_cast<size_t>(Entries.Num()) < Count)
                {
                    Entries.SetNum(IntCastChecked<int32>(Count));
                    Stamps.SetNum(IntCastChecked<int32>(Count), 0u);
                }
                if (++Stamp == 0u)
                {
                    Algo::Fill(Stamps, 0u);
                    Stamp = 1u;
                }
            }

            NODISCARD FORCEINLINE const T& Read(int32 Index) const
            {
                return Stamps[Index] == Stamp ? Entries[Index] : DefaultEntry;
            }

            // The first touch in a call starts the entry from its default, as a cleared array would have.
            NODISCARD FORCEINLINE T& Write(int32 Index)
            {
                if (Stamps[Index] != Stamp)
                {
                    Entries[Index] = DefaultEntry;
                    Stamps[Index]  = Stamp;
                }
                return Entries[Index];
            }
        };
    }

    namespace
    {
        // Stands in for a task list in the crowd tier, keeping only the per-frame payload and keying the topology by the path that emitted it.
        struct FRecordSink
        {
            FAnimTaskRecord*   Record;
            FAnimTaskList*     Captured      = nullptr;
            FSkeletonResource* Skeleton      = nullptr;
            int16              OutputTask    = FAnimTask::NoTask;
            bool               bLockRoot     = false;
            int32              RootBoneIndex = Constants::kIndexNone;

            // The op being run, which fixes every topology field a task takes from operands and immediates.
            uint32 CurrentOp = 0;
            int16  Count     = 0;
            uint64 Key       = 0x84222325CBF29CE4ull;

            FRecordSink(FAnimTaskRecord& InRecord, FAnimTaskList* InCaptured) : Record(&InRecord), Captured(InCaptured) {}

            FORCEINLINE void Mix(uint64 Word)
            {
                Key = (Key ^ Word) * 0x9E3779B97F4A7C15ull;
                Key ^= Key >> 29;
            }

            void Reset()
            {
                Record->Payload.Reset();
                if (Captured != nullptr)
                {
                    Captured->Reset();
                }
                Skeleton      = nullptr;
                OutputTask    = FAnimTask::NoTask;
                bLockRoot     = false;
                RootBoneIndex = Constants::kIndexNone;
                Count         = 0;
                Key           = 0x84222325CBF29CE4ull;
            }

            // Type, inputs, clip and bone space are the topology fields that can differ between two runs of one op, since a machine picks its source register by state.
            FORCEINLINE int16 Add(const FAnimTask& Task)
            {
                Mix((uint64)(uint16)CurrentOp | ((uint64)Task.Type << 16) | ((uint64)(Task.Space & 0xF) << 24) | ((uint64)(Task.Mode & 0xF) << 28)
                    | ((uint64)(uint16)Task.DepA << 32) | ((uint64)(uint16)Task.DepB << 48));
                if (Task.Type == EAnimTaskType::SampleClip)
                {
                    Mix((uint64)(uintptr_t)Task.Clip);
                }
                Anim::AppendTaskPayload(Task, Record->Payload);
                if (Captured != nullptr)
                {
                    Captured->Add(Task);
                }
                return Count++;
            }

            void Finish()
            {
                Mix((uint64)(uint16)OutputTask | ((uint64)bLockRoot << 16) | ((uint64)(uint32)RootBoneIndex << 32));
                Mix((uint64)(uintptr_t)Skeleton);
                Record->TopologyKey = Key;
                if (Captured != nullptr)
                {
                    Captured->Skeleton      = Skeleton;
                    Captured->OutputTask    = OutputTask;
                    Captured->bLockRoot     = bLockRoot;
                    Captured->RootBoneIndex = RootBoneIndex;
                }
            }
        };
    }

    // Registers a graph's update keeps on the stack before spilling to the heap, sized above the largest shipped graph.
    constexpr size_t kStackScalarRegisters = 1024;

    // One update, recording tasks into whichever sink the tier wants, so the hero and crowd tiers run the same code.
    template <typename TSink>
    static void RunGraph(const CAnimationGraph* Graph, const FAnimGraphPlan& Plan, FSkeletonResource* Skeleton, float DeltaTime, FAnimGraphVMState& State, TSink& OutTasks, FAnimGraphRootMotion& RootMotionInOut, TVector<FAnimNotifyEvent>* OutEvents, const FAnimMontagePlayer* Montages, const FAnimGraphSceneContext* SceneContext)
    {
        LUMINA_PROFILE_SCOPE();

        OutTasks.Reset();
        RootMotionInOut.Delta = FRootMotionDelta();

        if (Graph == nullptr || Skeleton == nullptr || Skeleton->GetNumBones() == 0)
        {
            return;
        }

        // An older opcode layout misparses operands into garbage, so refuse until the graph recompiles.
        if (Graph->BytecodeVersion != kAnimBytecodeVersion)
        {
            if (State.SourceGraph != Graph)
            {
                State.SourceGraph  = Graph;
                State.bInitialized = false;
                LOG_WARN("AnimationGraph '{}': compiled bytecode version {} does not match runtime version {}; "
                         "showing bind pose. Open and re-save the graph in the editor to recompile.",
                         *Graph->GetName(), Graph->BytecodeVersion, kAnimBytecodeVersion);
            }

            FAnimTask Ref;
            Ref.Type            = EAnimTaskType::ReferencePose;
            OutTasks.Skeleton   = Skeleton;
            OutTasks.OutputTask = OutTasks.Add(Ref);
            return;
        }

        // Re-initialize when the state is stale or sized for a different graph asset.
        if (!State.bInitialized ||
            State.SourceGraph != Graph ||
            (State.bPersistentRegisters && State.ScalarRegisters.Num() != Graph->NumScalarRegisters) ||
            State.StateSlots.Num() != Graph->NumStateSlots ||
            State.SyncGroups.Num() != Graph->NumSyncGroups ||
            State.CurveValues.Num() != Graph->CurveNames.Num() ||
            State.Parameters.Num() != Graph->Parameters.Num())
        {
            FAnimationGraphVM::InitState(Graph, State);
        }

        ++State.UpdateSerial;

        // Latch last update's blended durations and tracks, and re-arm the shared playheads.
        for (FAnimSyncGroup& Group : State.SyncGroups)
        {
            if (Group.bAdvanced)
            {
                Group.Duration  = Group.NextDuration;
                Group.Track     = Group.NextTrack;
                Group.bAdvanced = false;
            }
        }

        OutTasks.Skeleton = Skeleton;

        const int32 NumScalar = Graph->NumScalarRegisters;
        const int32 NumState  = State.StateSlots.Num();
        const int32 NumClips  = Graph->Clips.Num();
        const int32 NumParams = State.Parameters.Num();
        const int32 NumPose   = Graph->NumPoseRegisters;

        // A crowd instance starts every update from zeroed registers, which the record twin benchmark shows matches persistent ones.
        TVector<float, kStackScalarRegisters> StackScalars;
        float* Scalars = State.ScalarRegisters.GetData();
        if (!State.bPersistentRegisters)
        {
            StackScalars.Init(0.0f, NumScalar);
            Scalars = StackScalars.GetData();
        }

        // Object registers are pure dataflow within one call, so they are scratch, not per-instance state.
        const SIZE_T NumObjectRegs = Graph->NumObjectRegisters;
        const int32 NumObjectParams = State.ObjectParameters.Num();

        thread_local TVector<CObject*> ObjectRegs;
        ObjectRegs.Init(nullptr, IntCastChecked<int32>(NumObjectRegs));

        // Loads whose registers have no other writer were lifted out of the stream, so they run once here.
        for (const FAnimPlanConstant& Constant : Plan.Constants)
        {
            if (Constant.Register < NumScalar)
            {
                Scalars[Constant.Register] = Constant.Value;
            }
        }
        for (const FAnimPlanLoad& Load : Plan.ParameterLoads)
        {
            if (Load.Register < NumScalar)
            {
                Scalars[Load.Register] = Load.Source < NumParams ? State.Parameters[Load.Source] : 0.0f;
            }
        }
        for (const FAnimPlanLoad& Load : Plan.ObjectParameterLoads)
        {
            if (Load.Register < NumObjectRegs)
            {
                ObjectRegs[Load.Register] = Load.Source < NumObjectParams ? State.ObjectParameters[Load.Source].Get() : nullptr;
            }
        }
        for (const FAnimPlanLoad& Load : Plan.ObjectConstantLoads)
        {
            if (Load.Register < NumObjectRegs)
            {
                ObjectRegs[Load.Register] = Load.Source < (uint16)Graph->ObjectConstants.Num() ? Graph->ObjectConstants[Load.Source].Get() : nullptr;
            }
        }

        const auto ReadObjectReg = [&](uint16 Reg) -> CObject*
        {
            return Reg < NumObjectRegs ? ObjectRegs[Reg] : nullptr;
        };

        // AdvanceClock tags its clock scalar, SampleAnim adopts it, and blends combine what survives.
        struct FEventRange
        {
            uint16 Start = 0;
            uint16 End = 0;
            bool IsEmpty() const { return End <= Start; }
        };

        thread_local TVector<FAnimNotifyEvent> EventScratch;

        const bool bExtractRootMotion = RootMotionInOut.Mode == ERootMotionLockMode::FromAsset &&
                                        RootMotionInOut.RootBoneIndex != Constants::kIndexNone;

        EventScratch.Reset();

        // Copy FAnimNotifyEvent instead of scaling in place as a pose can be reused on both sides of a blend.
        const auto MixEvents = [](const FEventRange& A, float MulA, const FEventRange& B, float MulB, bool bSum) -> FEventRange
        {
            const uint16 Start = (uint16)EventScratch.Num();
            const auto Append = [&](const FEventRange& Range, float Mul)
            {
                for (uint16 i = Range.Start; i < Range.End && i < Start; ++i)
                {
                    FAnimNotifyEvent Event = EventScratch[i];
                    Event.Weight *= Mul;

                    FAnimNotifyEvent* Same = nullptr;
                    for (int32 j = Start; j < (uint16)EventScratch.Num(); ++j)
                    {
                        const FAnimNotifyEvent& Other = EventScratch[j];
                        if (Other.Notify == Event.Notify && Other.State == Event.State && Other.Animation == Event.Animation
                            && Other.Type == Event.Type && Other.Name == Event.Name && Other.Track == Event.Track)
                        {
                            Same = &EventScratch[j];
                            break;
                        }
                    }

                    if (Same == nullptr)
                    {
                        EventScratch.Add(Event);
                    }
                    else
                    {
                        Same->Weight = bSum ? Same->Weight + Event.Weight : Math::Max(Same->Weight, Event.Weight);
                    }
                }
            };

            Append(A, MulA);
            Append(B, MulB);
            return FEventRange{ Start, (uint16)EventScratch.Num() };
        };

        const auto ReadScalar = [&](uint16 Reg, float Default) -> float
        {
            return Reg < NumScalar ? Scalars[Reg] : Default;
        };

        // Lets a blend refine the group's blended duration and track from its alpha, consumed next update.
        struct FSyncTag
        {
            int32 Group = -1;
            float ClipDuration = 0.0f;
            const FSyncTrack* Track = nullptr;
        };

        // An advanced clock tags its scalar, and the sample that reads that scalar adopts the tags.
        struct FClockTag
        {
            FRootMotionDelta Delta;
            FEventRange      Events;
            FSyncTag         Sync;
        };

        // Writing a pose register records which task produces it, and reading one wires a dependency.
        struct FPoseTag
        {
            int16            Task = FAnimTask::NoTask;
            FRootMotionDelta Delta;
            FEventRange      Events;
            FSyncTag         Sync;
        };

        thread_local TCallScratch<FClockTag> ClockTags;
        thread_local TCallScratch<FPoseTag>  PoseTags;
        ClockTags.BeginCall(NumScalar);
        PoseTags.BeginCall(NumPose);

        const auto ClockTagOf = [&](uint16 Reg) -> const FClockTag&
        {
            return Reg < NumScalar ? ClockTags.Read(Reg) : ClockTags.DefaultEntry;
        };

        const auto DeltaOf = [&](uint16 Reg) -> FRootMotionDelta
        {
            return Reg < NumPose ? PoseTags.Read(Reg).Delta : FRootMotionDelta();
        };

        const auto EventsOf = [&](uint16 Reg) -> FEventRange
        {
            return Reg < NumPose ? PoseTags.Read(Reg).Events : FEventRange();
        };

        const auto SetPoseTags = [&](uint16 Reg, const FRootMotionDelta& Delta, const FEventRange& Events)
        {
            if (Reg < NumPose)
            {
                FPoseTag& Tag = PoseTags.Write(Reg);
                Tag.Delta  = Delta;
                Tag.Events = Events;
            }
        };

        const auto SyncOf = [&](uint16 Reg) -> FSyncTag
        {
            return Reg < NumPose ? PoseTags.Read(Reg).Sync : FSyncTag();
        };

        const auto SetPoseSync = [&](uint16 Reg, const FSyncTag& Tag)
        {
            if (Reg < NumPose)
            {
                PoseTags.Write(Reg).Sync = Tag;
            }
        };

        // A missing clip still has to answer, and the default track makes it a plain phase.
        static const FSyncTrack DefaultSyncTrack;

        const auto SyncTrackOf = [](const CAnimation* Clip) -> const FSyncTrack&
        {
            return Clip != nullptr ? Clip->GetSyncTrack() : DefaultSyncTrack;
        };

        const auto DurationOf = [](const CAnimation* Clip)
        {
            return Clip != nullptr ? Clip->GetDuration() : 0.0f;
        };

        // Every op that blends poses blends the curves identically, so a value tracks its branch weight.
        const int32 NumCurves = Graph->CurveNames.Num();

        // A register's curve row is zeroed the first time this call touches it rather than every row up front.
        thread_local TVector<float>  PoseCurves;
        thread_local TVector<uint32> PoseCurveStamps;
        thread_local TVector<float>  CurveScratch;
        if (PoseCurves.Num() < NumPose * NumCurves)
        {
            PoseCurves.SetNum(NumPose * NumCurves);
        }
        if (PoseCurveStamps.Num() < NumPose)
        {
            PoseCurveStamps.SetNum(NumPose, 0u);
        }
        const uint32 CurveStamp = PoseTags.Stamp;
        CurveScratch.Init(0.0f, NumCurves);

        if (!State.CurveValues.IsEmpty())
        {
            Memory::Memset(State.CurveValues.GetData(), 0, State.CurveValues.Num() * sizeof(float));
        }

        const auto CurvesOf = [&](uint16 Reg) -> float*
        {
            if (NumCurves == 0 || Reg >= NumPose)
            {
                return nullptr;
            }
            float* Row = PoseCurves.GetData() + (SIZE_T)Reg * NumCurves;
            if (PoseCurveStamps[Reg] != CurveStamp)
            {
                Memory::Memset(Row, 0, NumCurves * sizeof(float));
                PoseCurveStamps[Reg] = CurveStamp;
            }
            return Row;
        };

        const auto SampleClipCurvesInto = [&](float* Dst, const CAnimation* Clip, const FAnimGraphClipCurveMap* Map, float Time)
        {
            if (Dst == nullptr)
            {
                return;
            }

            Memory::Memset(Dst, 0, NumCurves * sizeof(float));
            if (Clip == nullptr || Map == nullptr)
            {
                return;
            }

            const TVector<FAnimationCurve>& Curves = Clip->GetCurves();
            const int32 Count = Math::Min(Curves.Num(), Map->Slots.Num());
            for (int32 i = 0; i < Count; ++i)
            {
                const int32 Slot = Map->Slots[i];
                if (Slot >= 0 && Slot < (int32)NumCurves)
                {
                    Dst[Slot] = Curves[i].Curve.Evaluate(Time);
                }
            }
        };

        const auto ClipCurveMapFor = [&](uint16 ClipIdx) -> const FAnimGraphClipCurveMap*
        {
            return ClipIdx < Graph->ClipCurveMaps.Num() ? &Graph->ClipCurveMaps[ClipIdx] : nullptr;
        };

        // Keyed on the graph too, since slot layout is per graph and one clip maps differently in each.
        struct FDynamicCurveMap
        {
            const CAnimationGraph* Graph = nullptr;
            const CAnimation* Clip = nullptr;
            FAnimGraphClipCurveMap Map;
        };

        // Fixed capacity so entries never move; a returned pointer stays valid until its slot recycles.
        static constexpr SIZE_T kMaxDynamicCurveMaps = 32;
        thread_local FDynamicCurveMap DynamicCurveMaps[kMaxDynamicCurveMaps];
        thread_local SIZE_T NextDynamicCurveMap = 0;

        const auto DynamicClipCurveMapFor = [&](const CAnimation* Clip) -> const FAnimGraphClipCurveMap*
        {
            if (Clip == nullptr || NumCurves == 0)
            {
                return nullptr;
            }

            for (const FDynamicCurveMap& Entry : DynamicCurveMaps)
            {
                if (Entry.Graph == Graph && Entry.Clip == Clip)
                {
                    return &Entry.Map;
                }
            }

            FDynamicCurveMap& Entry = DynamicCurveMaps[NextDynamicCurveMap];
            NextDynamicCurveMap = (NextDynamicCurveMap + 1) % kMaxDynamicCurveMaps;

            Entry.Graph = Graph;
            Entry.Clip  = Clip;
            Entry.Map.Slots.Reset();

            // Only slots the graph already declares can be driven; the bytecode addresses them by index.
            const TVector<FAnimationCurve>& Curves = Clip->GetCurves();
            Entry.Map.Slots.Reserve(Curves.Num());
            for (const FAnimationCurve& Curve : Curves)
            {
                Entry.Map.Slots.Add(Graph->FindCurveIndex(Curve.Name));
            }

            return &Entry.Map;
        };

        const auto ZeroCurves = [&](uint16 Dst)
        {
            if (float* D = CurvesOf(Dst))
            {
                Memory::Memset(D, 0, NumCurves * sizeof(float));
            }
        };

        const auto CopyCurves = [&](uint16 Dst, uint16 Src)
        {
            float* D = CurvesOf(Dst);
            if (D == nullptr)
            {
                return;
            }
            const float* S = CurvesOf(Src);
            if (S == nullptr)
            {
                Memory::Memset(D, 0, NumCurves * sizeof(float));
            }
            else if (S != D)
            {
                Memory::Memcpy(D, S, NumCurves * sizeof(float));
            }
        };

        // A curve missing from one side reads as 0 there, so it fades in/out with the blend.
        const auto LerpCurves = [&](uint16 Dst, uint16 A, uint16 B, float Alpha)
        {
            float* D = CurvesOf(Dst);
            if (D == nullptr)
            {
                return;
            }
            const float* SA = CurvesOf(A);
            const float* SB = CurvesOf(B);
            if (SA != nullptr && SB != nullptr)
            {
                SIMD::LerpArray(D, SA, SB, (int)NumCurves, Alpha);
                return;
            }

            for (int32 i = 0; i < NumCurves; ++i)
            {
                const float VA = SA != nullptr ? SA[i] : 0.0f;
                const float VB = SB != nullptr ? SB[i] : 0.0f;
                D[i] = VA + (VB - VA) * Alpha;
            }
        };

        const auto AddCurves = [&](uint16 Dst, uint16 Base, uint16 Delta, float Alpha)
        {
            float* D = CurvesOf(Dst);
            if (D == nullptr)
            {
                return;
            }
            const float* SBase  = CurvesOf(Base);
            const float* SDelta = CurvesOf(Delta);
            for (int32 i = 0; i < NumCurves; ++i)
            {
                D[i] = (SBase != nullptr ? SBase[i] : 0.0f) + (SDelta != nullptr ? SDelta[i] : 0.0f) * Alpha;
            }
        };

        // Zero initial velocity quintic decay, or the curves step at the transition.
        const auto InertializeCurves = [&](auto& Inert, uint16 Dst, bool bStart)
        {
            float* D = CurvesOf(Dst);
            if (D == nullptr)
            {
                return;
            }

            if (Inert.CurveOffsets.Num() != NumCurves)
            {
                Inert.CurveOffsets.Init(0.0f, NumCurves);
                Inert.PrevCurves.Init(0.0f, NumCurves);
                Inert.bHasCurveHistory = false;
            }

            if (bStart)
            {
                for (int32 i = 0; i < NumCurves; ++i)
                {
                    Inert.CurveOffsets[i] = Inert.bHasCurveHistory ? (Inert.PrevCurves[i] - D[i]) : 0.0f;
                }
            }

            if (Inert.bActive && Inert.Duration > 1e-5f)
            {
                const float U = Math::Clamp(Inert.Elapsed / Inert.Duration, 0.0f, 1.0f);
                const float Decay = InertializationDecay(U);
                for (int32 i = 0; i < NumCurves; ++i)
                {
                    D[i] += Inert.CurveOffsets[i] * Decay;
                }
            }

            Memory::Memcpy(Inert.PrevCurves.GetData(), D, NumCurves * sizeof(float));
            Inert.bHasCurveHistory = true;
        };

        // Reading a never-written register wires a bind-pose leaf, so malformed graphs degrade cleanly.
        const auto PoseTaskFor = [&](uint16 Reg) -> int16
        {
            if (Reg < NumPose && PoseTags.Read(Reg).Task != FAnimTask::NoTask)
            {
                return PoseTags.Read(Reg).Task;
            }
            FAnimTask Ref;
            Ref.Type = EAnimTaskType::ReferencePose;
            return OutTasks.Add(Ref);
        };

        const auto SetPoseTask = [&](uint16 Reg, int16 TaskIdx)
        {
            if (Reg < NumPose)
            {
                PoseTags.Write(Reg).Task = TaskIdx;
            }
        };

        const auto MachineIsValid = [&](uint16 SmIdx) -> bool
        {
            if (SmIdx >= Graph->StateMachines.Num() || SmIdx >= State.Inertializers.Num())
            {
                return false;
            }
            const FAnimGraphStateMachine& SM = Graph->StateMachines[SmIdx];
            return !SM.StatePoseRegisters.IsEmpty() && SM.CurrentStateSlot < NumState &&
                   SM.FromStateSlot < NumState && SM.TimeInStateSlot < NumState;
        };

        struct FMachineDecision
        {
            int32 Current = 0;
            int32 From    = -1;
            bool  bStart  = false;
            bool  bValid  = false;
        };

        // Decided once the current state has run, so the edge can read its curves and finished flag.
        thread_local TVector<FMachineDecision> Decisions;
        Decisions.Init(FMachineDecision(), Graph->StateMachines.Num());

        const auto DecideTransition = [&](uint16 SmIdx) -> FMachineDecision
        {
            const FAnimGraphStateMachine& SM = Graph->StateMachines[SmIdx];
            const int32 NumStates = SM.StatePoseRegisters.Num();
            FAnimInertializer& Inert = State.Inertializers[SmIdx];

            FMachineDecision Out;
            Out.bValid  = true;
            Out.Current = Math::Clamp((int32)State.StateSlots[SM.CurrentStateSlot], 0, NumStates - 1);
            Out.From    = (int32)State.StateSlots[SM.FromStateSlot];

            // A machine that sat in a skipped state missed the updates that would have finished its blend.
            if (Inert.LastUpdate + 1 != State.UpdateSerial)
            {
                Inert.bActive = false;
                Out.From = -1;
            }

            // Terms read the state we are in now, so this is gathered before any edge fires.
            Detail::FTransitionContext TransitionContext;
            TransitionContext.TimeInState = State.StateSlots[SM.TimeInStateSlot];
            TransitionContext.Curves      = CurvesOf(SM.StatePoseRegisters[Out.Current]);
            TransitionContext.NumCurves   = NumCurves;
            if (Out.Current < SM.StateFinishedRegisters.Num())
            {
                TransitionContext.ClipFinished = ReadScalar(SM.StateFinishedRegisters[Out.Current], 0.0f);
            }

            // Any matching edge when stable, only interruptible ones mid-transition, first passing edge wins.
            const bool bTransitioning = Out.From >= 0;
            const auto TryTransition = [&](const FAnimGraphTransition& Transition) -> bool
            {
                if (bTransitioning && !Transition.bCanInterrupt)
                {
                    return false;
                }
                const bool bFromMatches = (Transition.FromState == Out.Current) || (Transition.FromState < 0);
                if (!bFromMatches ||
                    Transition.ToState == Out.Current ||
                    Transition.ToState < 0 ||
                    Transition.ToState >= NumStates)
                {
                    return false;
                }
                if (!Detail::EvalTransitionCondition(Transition, Graph, State.Parameters, TransitionContext))
                {
                    return false;
                }
                Out.From       = Out.Current;
                Out.Current    = Transition.ToState;
                Inert.Duration = Math::Max(Transition.BlendDuration, 0.0f);
                Out.bStart     = true;
                return true;
            };

            // The per-state table skips every edge leaving some other state, and a graph built without it scans them all.
            if (static_cast<size_t>(SM.TransitionsByStateStart.Num()) == (SIZE_T)NumStates + 1)
            {
                const uint32 First = SM.TransitionsByStateStart[Out.Current];
                const uint32 End   = SM.TransitionsByStateStart[Out.Current + 1];
                for (uint32 i = First; i < End; ++i)
                {
                    if (TryTransition(SM.Transitions[SM.TransitionsByState[i]]))
                    {
                        break;
                    }
                }
            }
            else
            {
                for (const FAnimGraphTransition& Transition : SM.Transitions)
                {
                    if (TryTransition(Transition))
                    {
                        break;
                    }
                }
            }
            return Out;
        };

        const FAnimPlanOp* Ops = Plan.Ops.GetData();
        const uint32 NumOps = (uint32)Plan.Ops.Num();
        uint32 Pc = 0;

        // A machine whose states carry their bytecode ranges runs only the one it is in, then returns here.
        struct FMachineFrame
        {
            uint16 SmIdx      = 0;
            bool   bRanTarget = false;
            SIZE_T ReturnAt   = 0;
            SIZE_T StatesEnd  = 0;
            SIZE_T Table      = 0;
        };

        thread_local TVector<FMachineFrame> MachineFrames;
        MachineFrames.Reset();

        const auto StateCodeOffset = [&](SIZE_T Table, int32 StateIndex, bool bEnd) -> SIZE_T
        {
            return (SIZE_T)Plan.Jumps[(int32)Table + 1 + StateIndex * 2 + (bEnd ? 1 : 0)];
        };

        while (Pc < NumOps)
        {
            if (!MachineFrames.IsEmpty() && Pc == MachineFrames.Last().ReturnAt)
            {
                FMachineFrame& Frame = MachineFrames.Last();
                if (!Frame.bRanTarget)
                {
                    const FMachineDecision Decision = DecideTransition(Frame.SmIdx);
                    Decisions[Frame.SmIdx] = Decision;

                    // The state entered this update shows this update, as it would had every state run.
                    if (Decision.bStart)
                    {
                        Frame.bRanTarget = true;
                        Frame.ReturnAt   = StateCodeOffset(Frame.Table, Decision.Current, true);
                        Pc               = (uint32)StateCodeOffset(Frame.Table, Decision.Current, false);
                        continue;
                    }
                }

                Pc = (uint32)Frame.StatesEnd;
                MachineFrames.Pop();
                continue;
            }

            const FAnimPlanOp& Instruction = Ops[Pc++];
            if constexpr (requires { OutTasks.CurrentOp; })
            {
                OutTasks.CurrentOp = Pc;
            }
            const EAnimOp Op = (EAnimOp)Instruction.Op;
            Detail::FPlanOperands Reader{ &Instruction, Plan.Immediates.GetData() + Instruction.Extra };

            switch (Op)
            {
            case EAnimOp::Halt:
            {
                Pc = NumOps;
                break;
            }

            case EAnimOp::LoadConst:
            {
                const float Imm  = Reader.Read<float>();
                const uint16 Dst = Reader.Read<uint16>();
                if (Dst < NumScalar)
                {
                    Scalars[Dst] = Imm;
                }
                break;
            }

            case EAnimOp::LoadParam:
            {
                const uint16 ParamIdx = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();
                if (Dst < NumScalar)
                {
                    Scalars[Dst] = ParamIdx < NumParams ? State.Parameters[ParamIdx] : 0.0f;
                }
                break;
            }

            case EAnimOp::LoadObjectParam:
            {
                const uint16 ParamIdx = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();
                if (Dst < NumObjectRegs)
                {
                    ObjectRegs[Dst] = ParamIdx < NumObjectParams ? State.ObjectParameters[ParamIdx].Get() : nullptr;
                }
                break;
            }

            case EAnimOp::LoadObjectConst:
            {
                const uint16 ConstIdx = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();
                if (Dst < NumObjectRegs)
                {
                    ObjectRegs[Dst] = ConstIdx < (uint16)Graph->ObjectConstants.Num()
                        ? Graph->ObjectConstants[ConstIdx].Get()
                        : nullptr;
                }
                break;
            }

            case EAnimOp::ScalarOp:
            {
                const EAnimScalarOp SubOp = (EAnimScalarOp)Reader.Read<uint8>();
                const uint16 A   = Reader.Read<uint16>();
                const uint16 B   = Reader.Read<uint16>();
                const uint16 Dst = Reader.Read<uint16>();
                if (A < NumScalar && B < NumScalar && Dst < NumScalar)
                {
                    Scalars[Dst] = Detail::ApplyScalarOp(SubOp, Scalars[A], Scalars[B]);
                }
                break;
            }

            // Identical operand layout; only how the clip is addressed differs.
            case EAnimOp::AdvanceClock:
            case EAnimOp::AdvanceClockDyn:
            {
                const bool bDynamicClip   = Op == EAnimOp::AdvanceClockDyn;
                const uint16 StateIdx     = Reader.Read<uint16>();
                const uint16 SpeedReg     = Reader.Read<uint16>();
                const uint16 ClipIdx      = Reader.Read<uint16>();
                const uint16 LoopModeReg  = Reader.Read<uint16>();
                const uint16 StartPosReg  = Reader.Read<uint16>();
                const uint16 SeededSlot   = Reader.Read<uint16>();
                const uint16 DstClock     = Reader.Read<uint16>();
                const uint16 DstFinished  = Reader.Read<uint16>();
                const uint16 SyncGroup    = Reader.Read<uint16>();

                const EClipLoopMode Mode = Detail::ReadEnumReg<EClipLoopMode>(Scalars, NumScalar, LoopModeReg, (int32)EClipLoopMode::PlayOnce);

                if (StateIdx < NumState)
                {
                    CAnimation* Clip = bDynamicClip
                        ? Cast<CAnimation>(ReadObjectReg(ClipIdx))
                        : ((ClipIdx < NumClips && Graph->Clips[ClipIdx].IsValid()) ? Graph->Clips[ClipIdx].Get() : nullptr);

                    const float Duration = Clip ? Clip->GetDuration() : 0.0f;

                    // Seeding waits for a clip, so a dynamic clip that resolves late still starts where it was asked to.
                    bool bStartedThisUpdate = false;
                    if (Clip != nullptr && SeededSlot < NumState && State.StateSlots[SeededSlot] < 0.5f)
                    {
                        State.StateSlots[SeededSlot] = 1.0f;
                        State.StateSlots[StateIdx]   = Math::Clamp(ReadScalar(StartPosReg, 0.0f), 0.0f, Duration);
                        bStartedThisUpdate = true;
                    }

                    const float PrevClock = State.StateSlots[StateIdx];
                    const float Speed = ReadScalar(SpeedReg, 1.0f);
                    float Clock = PrevClock + DeltaTime * Speed;
                    float PrevSampleTime = PrevClock;
                    float Finished = 0.0f;
                    bool bSynced = false;
                    int32 WholeLoops = 0;

                    // The playhead advances once per update at the group's blended rate, and synced clips loop.
                    if (SyncGroup != kAnimNoSyncGroup && SyncGroup < State.SyncGroups.Num() && Duration > 0.0f)
                    {
                        FAnimSyncGroup& Group = State.SyncGroups[SyncGroup];
                        const FSyncTrack& ClipTrack = Clip->GetSyncTrack();

                        if (!Group.bAdvanced)
                        {
                            Group.bAdvanced    = true;
                            Group.NextDuration = Duration;
                            Group.NextTrack    = ClipTrack;

                            if (!Group.bHasTrack)
                            {
                                Group.bHasTrack = true;
                                Group.Track     = ClipTrack;
                                Group.Position  = Group.Track.GetPosition(0.0f);
                            }

                            Group.PrevPosition = Group.Position;

                            const float GroupDuration = Group.Duration > 1e-4f ? Group.Duration : Duration;
                            const float GroupCycles = (DeltaTime * Speed) / GroupDuration;
                            Group.Position   = Group.Track.Advance(Group.Position, GroupCycles);
                            Group.WholeLoops = WholeLoopsIn(GroupCycles);
                        }

                        // The shared position lands on each clip's own markers, so the cycles line up.
                        PrevSampleTime = ClipTrack.GetPercentThrough(Group.PrevPosition) * Duration;
                        Clock          = ClipTrack.GetPercentThrough(Group.Position) * Duration;
                        WholeLoops     = Group.WholeLoops;
                        bSynced        = true;
                    }
                    else if (Duration > 0.0f)
                    {
                        if (Mode == EClipLoopMode::Loop)
                        {
                            WholeLoops = WholeLoopsIn((DeltaTime * Speed) / Duration);
                            Clock = fmodf(Clock, Duration);
                            if (Clock < 0.0f)
                            {
                                Clock += Duration;
                            }
                        }
                        else // PlayOnce clamps at the end and signals finished.
                        {
                            if (Clock >= Duration)
                            {
                                Clock    = Duration;
                                Finished = 1.0f;
                            }
                            else if (Clock < 0.0f)
                            {
                                Clock = 0.0f;
                            }
                        }
                    }

                    if (CVarDumpGraphClocks.GetValue())
                    {
                        LOG_INFO("[AnimClock] state={} speedReg={} speed={} clip={} prev={} clock={} sync={}",
                                 StateIdx, SpeedReg, Speed,
                                 Clip != nullptr ? *Clip->GetName() : "<null>",
                                 PrevClock, Clock, SyncGroup == kAnimNoSyncGroup ? -1 : (int32)SyncGroup);
                    }

                    State.StateSlots[StateIdx] = Clock;
                    if (DstClock < NumScalar)
                    {
                        Scalars[DstClock] = Clock;

                        const bool bLooping = bSynced || Mode == EClipLoopMode::Loop;

                        if (bSynced)
                        {
                            ClockTags.Write(DstClock).Sync = FSyncTag{ (int32)SyncGroup, Duration, &Clip->GetSyncTrack() };
                        }

                        // bHasMotion stays set even on a paused frame, so the branch keeps reading as root-motion driven.
                        if (bExtractRootMotion && Clip != nullptr && Clip->bEnableRootMotion
                            && !Clip->bLockRootMotion && !Clip->IsAdditive())
                        {
                            FRootMotionDelta ClipDelta;
                            if (Clock != PrevSampleTime || WholeLoops > 0)
                            {
                                ClipDelta = RootMotion::ExtractRootDelta(Clip, Skeleton, RootMotionInOut.RootBoneIndex,
                                                                         PrevSampleTime, Clock, bLooping, Duration, WholeLoops);
                            }
                            ClipDelta.bHasMotion   = true;
                            ClockTags.Write(DstClock).Delta = ClipDelta;
                        }

                        // Point notifies crossed by this advance, tagged the same way.
                        if (OutEvents != nullptr && Clip != nullptr && (Clock != PrevSampleTime || WholeLoops > 0) && Clip->HasNotifies())
                        {
                            // Crossing is (Prev, Cur], so a just-started clip would never fire a notify sitting on its start.
                            const float NotifyFromTime = bStartedThisUpdate ? PrevSampleTime - 1e-4f : PrevSampleTime;
                            const uint16 EventStart = (uint16)EventScratch.Num();
                            AnimEvents::CollectTriggeredNotifies(Clip, NotifyFromTime, Clock, bLooping, 1.0f, EventScratch, WholeLoops);
                            ClockTags.Write(DstClock).Events = { EventStart, (uint16)EventScratch.Num() };
                        }
                    }
                    if (DstFinished < NumScalar)
                    {
                        Scalars[DstFinished] = Finished;
                    }
                }
                break;
            }

            case EAnimOp::SampleAnim:
            case EAnimOp::SampleAnimDyn:
            {
                const bool bDynamicClip = Op == EAnimOp::SampleAnimDyn;
                const uint16 ClipIdx = Reader.Read<uint16>();
                const uint16 TimeReg = Reader.Read<uint16>();
                const uint16 Dst     = Reader.Read<uint16>();

                CAnimation* Clip = bDynamicClip
                    ? Cast<CAnimation>(ReadObjectReg(ClipIdx))
                    : ((ClipIdx < NumClips && Graph->Clips[ClipIdx].IsValid()) ? Graph->Clips[ClipIdx].Get() : nullptr);

                FAnimTask Task;
                if (Clip != nullptr)
                {
                    Task.Type = EAnimTaskType::SampleClip;
                    Task.Clip = Clip;
                    Task.Time = ReadScalar(TimeReg, 0.0f);
                }
                else
                {
                    Task.Type = EAnimTaskType::ReferencePose;
                }
                SetPoseTask(Dst, OutTasks.Add(Task));

                SampleClipCurvesInto(CurvesOf(Dst), Task.Clip,
                                     bDynamicClip ? DynamicClipCurveMapFor(Task.Clip) : ClipCurveMapFor(ClipIdx),
                                     Task.Time);

                // Adopt the clock's root-motion / event / sync tags onto the sampled pose.
                const FClockTag& Clock = ClockTagOf(TimeReg);
                SetPoseTags(Dst, Clock.Delta, Clock.Events);
                SetPoseSync(Dst, Clock.Sync);
                break;
            }

            case EAnimOp::SampleBlendSpace:
            case EAnimOp::SampleBlendSpaceDyn:
            {
                const bool bDynamicBlendSpace = Op == EAnimOp::SampleBlendSpaceDyn;
                const uint16 BlendSpaceIdx = Reader.Read<uint16>();
                const uint16 XReg          = Reader.Read<uint16>();
                const uint16 YReg          = Reader.Read<uint16>();
                const uint16 SpeedReg      = Reader.Read<uint16>();
                const uint16 PhaseSlot     = Reader.Read<uint16>();
                const uint16 StartPosReg   = Reader.Read<uint16>();
                const uint16 SeededSlot    = Reader.Read<uint16>();
                const uint16 SmoothSlot    = Reader.Read<uint16>();
                const uint16 Dst           = Reader.Read<uint16>();

                const CBlendSpace* BlendSpace = bDynamicBlendSpace
                    ? Cast<CBlendSpace>(ReadObjectReg(BlendSpaceIdx))
                    : ((BlendSpaceIdx < (uint16)Graph->BlendSpaces.Num()) ? Graph->BlendSpaces[BlendSpaceIdx].Get() : nullptr);

                if (BlendSpace == nullptr)
                {
                    FAnimTask Task;
                    Task.Type = EAnimTaskType::ReferencePose;
                    SetPoseTask(Dst, OutTasks.Add(Task));
                    ZeroCurves(Dst);
                    break;
                }

                const float RawX = ReadScalar(XReg, 0.0f);
                const float RawY = ReadScalar(YReg, 0.0f);

                // Four consecutive slots the compiler reserved as a block, x value and velocity then y.
                float* SmoothState = ((SIZE_T)SmoothSlot + 3 < static_cast<size_t>(NumState))
                    ? &State.StateSlots[SmoothSlot] : nullptr;

                // Seeding waits for a resolved blend space, so a dynamic asset that arrives late still starts on phase.
                bool bSeededThisUpdate = false;
                if (SeededSlot < NumState && State.StateSlots[SeededSlot] < 0.5f)
                {
                    State.StateSlots[SeededSlot] = 1.0f;
                    bSeededThisUpdate = true;

                    if (SmoothState != nullptr)
                    {
                        BlendSpace->AxisX.SnapSmoothing(RawX, SmoothState[0], SmoothState[1]);
                        BlendSpace->AxisY.SnapSmoothing(RawY, SmoothState[2], SmoothState[3]);
                    }
                }

                float InputX = RawX;
                float InputY = RawY;
                if (SmoothState != nullptr)
                {
                    InputX = BlendSpace->AxisX.Smooth(RawX, DeltaTime, SmoothState[0], SmoothState[1]);

                    if (BlendSpace->AxisCount == EBlendSpaceAxes::Two)
                    {
                        InputY = BlendSpace->AxisY.Smooth(RawY, DeltaTime, SmoothState[2], SmoothState[3]);
                    }
                }

                FBlendSpaceWeights Weights;
                BlendSpace->Evaluate(FVector2(InputX, InputY), Weights);

                if (Weights.Count == 0)
                {
                    FAnimTask Task;
                    Task.Type = EAnimTaskType::ReferencePose;
                    SetPoseTask(Dst, OutTasks.Add(Task));
                    ZeroCurves(Dst);
                    break;
                }

                const FAnimGraphBlendSpaceCurveMap* BlendSpaceCurves =
                    (!bDynamicBlendSpace && BlendSpaceIdx < Graph->BlendSpaceCurveMaps.Num())
                    ? &Graph->BlendSpaceCurveMaps[BlendSpaceIdx] : nullptr;
                float* DstCurves = CurvesOf(Dst);

                // The samples' sync tracks fold together the same way their poses do, carrying the weights.
                thread_local FSyncTrack BlendSpaceTrack;
                BlendSpaceTrack = FSyncTrack();

                float BlendedDuration = 0.0f;
                float FoldWeight = 0.0f;

                for (int32 i = 0; i < Weights.Count; ++i)
                {
                    const int32 FoldSample = Weights.SampleIndices[i];
                    CAnimation* FoldClip = (FoldSample >= 0 && FoldSample < BlendSpace->Samples.Num())
                        ? BlendSpace->Samples[FoldSample].Animation.Get() : nullptr;

                    // An unassigned sample has no cycle, so it must not drag the blended duration toward zero.
                    if (FoldClip == nullptr)
                    {
                        continue;
                    }

                    const FSyncTrack& FoldTrack = SyncTrackOf(FoldClip);

                    FoldWeight += Weights.Weights[i];
                    const float FoldAlpha = FoldWeight > 1e-5f ? (Weights.Weights[i] / FoldWeight) : 0.0f;

                    BlendedDuration = FSyncTrack::BlendDuration(BlendedDuration, DurationOf(FoldClip),
                                                                BlendSpaceTrack.NumEvents(), FoldTrack.NumEvents(),
                                                                FoldAlpha);

                    BlendSpaceTrack.BuildBlended(BlendSpaceTrack, FoldTrack, FoldAlpha);
                }

                // The start position is a fraction of the clip, which only the blended track can place.
                if (bSeededThisUpdate && PhaseSlot < NumState)
                {
                    State.StateSlots[PhaseSlot] = BlendSpaceTrack.GetPosition(Math::Saturate(ReadScalar(StartPosReg, 0.0f))).ToFloat();
                }

                // The playhead speed comes from the blended duration, so it retimes as the blend moves.
                const float PrevSlotValue = (PhaseSlot < (uint16)State.StateSlots.Num()) ? State.StateSlots[PhaseSlot] : 0.0f;
                const FSyncPosition PrevPosition = FSyncPosition::FromFloat(PrevSlotValue);
                FSyncPosition Position = PrevPosition;
                int32 WholeLoops = 0;

                if (BlendedDuration > 1e-4f)
                {
                    const float Cycles = (DeltaTime * ReadScalar(SpeedReg, 1.0f)) / BlendedDuration;
                    Position   = BlendSpaceTrack.Advance(PrevPosition, Cycles);
                    WholeLoops = WholeLoopsIn(Cycles);
                }

                if (PhaseSlot < (uint16)State.StateSlots.Num())
                {
                    State.StateSlots[PhaseSlot] = Position.ToFloat();
                }

                int16 Accumulated = FAnimTask::NoTask;
                float AccumulatedWeight = 0.0f;

                // A sample contributing 20% of the pose contributes 20% of the motion.
                FRootMotionDelta BlendedDelta;
                const uint16 EventStart = (uint16)EventScratch.Num();

                for (int32 i = 0; i < Weights.Count; ++i)
                {
                    const SBlendSpaceSample& Sample = BlendSpace->Samples[Weights.SampleIndices[i]];
                    CAnimation* SampleClip = Sample.Animation.Get();

                    // The shared position lands on each sample's own markers, so the cycles line up.
                    const FSyncTrack& SampleTrack = SyncTrackOf(SampleClip);
                    const float SampleDuration = DurationOf(SampleClip);
                    const float PrevSampleTime = SampleTrack.GetPercentThrough(PrevPosition) * SampleDuration;
                    const float SampleTime     = SampleTrack.GetPercentThrough(Position) * SampleDuration;

                    FAnimTask Task;
                    if (SampleClip != nullptr)
                    {
                        Task.Type = EAnimTaskType::SampleClip;
                        Task.Clip = SampleClip;
                        Task.Time = SampleTime;
                    }
                    else
                    {
                        Task.Type = EAnimTaskType::ReferencePose;
                    }

                    const int16 SampleTask = OutTasks.Add(Task);

                    FRootMotionDelta SampleDelta;
                    if (bExtractRootMotion && SampleClip != nullptr
                        && SampleClip->bEnableRootMotion && !SampleClip->bLockRootMotion)
                    {
                        if (SampleTime != PrevSampleTime || WholeLoops > 0)
                        {
                            SampleDelta = RootMotion::ExtractRootDelta(SampleClip, Skeleton, RootMotionInOut.RootBoneIndex,
                                                                       PrevSampleTime, SampleTime, true, SampleDuration, WholeLoops);
                        }

                        // Held even on a paused frame so the branch keeps reading as root-motion driven.
                        SampleDelta.bHasMotion = true;
                    }

                    if (OutEvents != nullptr && SampleClip != nullptr
                        && (SampleTime != PrevSampleTime || WholeLoops > 0) && SampleClip->HasNotifies())
                    {
                        AnimEvents::CollectTriggeredNotifies(SampleClip, PrevSampleTime, SampleTime, true,
                                                             Weights.Weights[i], EventScratch, WholeLoops);
                    }

                    const int32 SampleIndex = Weights.SampleIndices[i];
                    const FAnimGraphClipCurveMap* SampleCurveMap = bDynamicBlendSpace
                        ? DynamicClipCurveMapFor(SampleClip)
                        : ((BlendSpaceCurves != nullptr && SampleIndex >= 0 && SampleIndex < BlendSpaceCurves->SampleMaps.Num())
                           ? &BlendSpaceCurves->SampleMaps[SampleIndex] : nullptr);

                    if (Accumulated == FAnimTask::NoTask)
                    {
                        Accumulated = SampleTask;
                        AccumulatedWeight = Weights.Weights[i];
                        BlendedDelta = SampleDelta;
                        SampleClipCurvesInto(DstCurves, SampleClip, SampleCurveMap, SampleTime);
                        continue;
                    }

                    // Folded in sequentially, so three barycentric weights collapse to two blends.
                    AccumulatedWeight += Weights.Weights[i];
                    const float FoldAlpha = AccumulatedWeight > 1e-5f ? (Weights.Weights[i] / AccumulatedWeight) : 0.0f;

                    FAnimTask BlendTask;
                    BlendTask.Type = EAnimTaskType::Blend;
                    BlendTask.DepA = Accumulated;
                    BlendTask.DepB = SampleTask;
                    BlendTask.Alpha = FoldAlpha;

                    Accumulated = OutTasks.Add(BlendTask);
                    BlendedDelta = RootMotion::BlendRootMotion(BlendedDelta, SampleDelta, FoldAlpha);

                    if (DstCurves != nullptr)
                    {
                        SampleClipCurvesInto(CurveScratch.GetData(), SampleClip, SampleCurveMap, SampleTime);
                        for (int32 c = 0; c < NumCurves; ++c)
                        {
                            DstCurves[c] += (CurveScratch[c] - DstCurves[c]) * FoldAlpha;
                        }
                    }
                }

                SetPoseTask(Dst, Accumulated);
                SetPoseTags(Dst, BlendedDelta, FEventRange{ EventStart, (uint16)EventScratch.Num() });
                break;
            }

            case EAnimOp::RefPose:
            {
                const uint16 Dst = Reader.Read<uint16>();
                FAnimTask Task;
                Task.Type = EAnimTaskType::ReferencePose;
                SetPoseTask(Dst, OutTasks.Add(Task));
                SetPoseTags(Dst, FRootMotionDelta(), FEventRange());
                SetPoseSync(Dst, FSyncTag());
                ZeroCurves(Dst);
                break;
            }

            case EAnimOp::Blend:
            {
                const uint16 A     = Reader.Read<uint16>();
                const uint16 B     = Reader.Read<uint16>();
                const uint16 Alpha = Reader.Read<uint16>();
                const uint16 Dst   = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::Blend;
                Task.DepA  = PoseTaskFor(A);
                Task.DepB  = PoseTaskFor(B);
                Task.Alpha = ReadScalar(Alpha, 0.0f);
                SetPoseTask(Dst, OutTasks.Add(Task));

                const float BlendAlpha = Math::Clamp(Task.Alpha, 0.0f, 1.0f);
                LerpCurves(Dst, A, B, BlendAlpha);
                SetPoseTags(Dst,
                            RootMotion::BlendRootMotion(DeltaOf(A), DeltaOf(B), BlendAlpha),
                            MixEvents(EventsOf(A), 1.0f - BlendAlpha, EventsOf(B), BlendAlpha, true));

                // Consumed next update, so the weights are one frame latent.
                const FSyncTag SyncA = SyncOf(A);
                const FSyncTag SyncB = SyncOf(B);
                if (SyncA.Group >= 0 && SyncA.Group == SyncB.Group && SyncA.Group < State.SyncGroups.Num()
                    && SyncA.Track != nullptr && SyncB.Track != nullptr)
                {
                    FAnimSyncGroup& Group = State.SyncGroups[SyncA.Group];
                    const float Blended = FSyncTrack::BlendDuration(SyncA.ClipDuration, SyncB.ClipDuration,
                                                                    SyncA.Track->NumEvents(), SyncB.Track->NumEvents(),
                                                                    BlendAlpha);

                    Group.NextDuration = Blended;
                    Group.NextTrack.BuildBlended(*SyncA.Track, *SyncB.Track, BlendAlpha);
                    SetPoseSync(Dst, FSyncTag{ SyncA.Group, Blended, &Group.NextTrack });
                }
                else
                {
                    SetPoseSync(Dst, SyncA.Group >= 0 ? SyncA : SyncB);
                }
                break;
            }

            case EAnimOp::BlendMasked:
            {
                const uint16 A       = Reader.Read<uint16>();
                const uint16 B       = Reader.Read<uint16>();
                const uint16 Alpha   = Reader.Read<uint16>();
                const uint16 MaskIdx = Reader.Read<uint16>();
                const uint16 Dst     = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::BlendMasked;
                Task.DepA  = PoseTaskFor(A);
                Task.DepB  = PoseTaskFor(B);
                Task.Alpha = ReadScalar(Alpha, 0.0f);
                // Out-of-range mask index falls back to a whole-skeleton blend (null weights).
                Task.MaskWeights = MaskIdx < Graph->BoneMasks.Num() ? &Graph->BoneMasks[MaskIdx].Weights : nullptr;
                SetPoseTask(Dst, OutTasks.Add(Task));

                // A layered blend keeps the base's root motion, while events from both layers fire at full weight.
                SetPoseTags(Dst, DeltaOf(A), MixEvents(EventsOf(A), 1.0f, EventsOf(B), 1.0f, false));
                SetPoseSync(Dst, SyncOf(A));
                LerpCurves(Dst, A, B, Math::Clamp(Task.Alpha, 0.0f, 1.0f));
                break;
            }

            case EAnimOp::MakeAdditive:
            case EAnimOp::MakeAdditiveEx:
            {
                const uint16 Src = Reader.Read<uint16>();

                uint16 Base  = kAnimNoPoseRegister;
                uint8  Space = (uint8)EPoseAdditiveSpace::LocalSpace;
                if (Op == EAnimOp::MakeAdditiveEx)
                {
                    Base  = Reader.Read<uint16>();
                    Space = Reader.Read<uint8>() == (uint8)EAdditiveSpace::MeshSpace
                        ? (uint8)EPoseAdditiveSpace::MeshSpace
                        : (uint8)EPoseAdditiveSpace::LocalSpace;
                }

                const uint16 Dst = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type = EAnimTaskType::MakeAdditive;
                Task.DepA = PoseTaskFor(Src);
                Task.DepB = Base != kAnimNoPoseRegister ? PoseTaskFor(Base) : FAnimTask::NoTask;
                Task.AdditiveSpace = Space;
                SetPoseTask(Dst, OutTasks.Add(Task));

                // A delta pose carries no root motion of its own; its events and curves ride along.
                SetPoseTags(Dst, FRootMotionDelta(), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::SmoothScalar:
            {
                const uint16 ValueReg    = Reader.Read<uint16>();
                const uint16 HalfLifeReg = Reader.Read<uint16>();
                const uint16 ValueSlot   = Reader.Read<uint16>();
                const uint16 SeededSlot  = Reader.Read<uint16>();
                const uint16 Dst         = Reader.Read<uint16>();

                const float Target   = ReadScalar(ValueReg, 0.0f);
                const float HalfLife = Math::Max(ReadScalar(HalfLifeReg, 0.0f), 0.0f);

                float Result = Target;
                if (ValueSlot < NumState && SeededSlot < NumState)
                {
                    // The first frame snaps, or every graph would ease up from zero on spawn.
                    const bool bSeeded = State.StateSlots[SeededSlot] > 0.5f;
                    if (bSeeded && HalfLife > 1e-5f && DeltaTime > 0.0f)
                    {
                        const float Alpha = 1.0f - Math::Exp(-DeltaTime * 0.6931472f / HalfLife);
                        Result = State.StateSlots[ValueSlot] + (Target - State.StateSlots[ValueSlot]) * Alpha;
                    }

                    State.StateSlots[ValueSlot]  = Result;
                    State.StateSlots[SeededSlot] = 1.0f;
                }

                if (Dst < NumScalar)
                {
                    Scalars[Dst] = Result;
                }
                break;
            }

            case EAnimOp::FABRIK:
            {
                const uint16 Src        = Reader.Read<uint16>();
                const uint16 AlphaReg   = Reader.Read<uint16>();
                const uint16 TxReg      = Reader.Read<uint16>();
                const uint16 TyReg      = Reader.Read<uint16>();
                const uint16 TzReg      = Reader.Read<uint16>();
                const uint16 RootIdx    = Reader.Read<uint16>();
                const uint16 TipIdx     = Reader.Read<uint16>();
                const uint16 Iterations = Reader.Read<uint16>();
                const uint16 Dst        = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::FABRIK;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = FVector3(ReadScalar(TxReg, 0.0f), ReadScalar(TyReg, 0.0f), ReadScalar(TzReg, 0.0f));
                Task.BoneA = RootIdx;
                Task.BoneB = TipIdx;
                Task.BoneC = Iterations;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::SpringChain:
            {
                const uint16 Src          = Reader.Read<uint16>();
                const uint16 AlphaReg     = Reader.Read<uint16>();
                const uint16 StiffnessReg = Reader.Read<uint16>();
                const uint16 DampingReg   = Reader.Read<uint16>();
                const uint16 GravityReg   = Reader.Read<uint16>();
                const uint16 RootIdx      = Reader.Read<uint16>();
                const uint16 TipIdx       = Reader.Read<uint16>();
                const uint16 Index        = Reader.Read<uint16>();
                const uint16 Dst          = Reader.Read<uint16>();

                if (Index < State.SpringChains.Num())
                {
                    AnimPose::FSpringChain& Spring = State.SpringChains[Index];
                    if (Spring.LastUpdate + 1 != State.UpdateSerial)
                    {
                        Spring.Count = 0;
                    }
                    Spring.LastUpdate = State.UpdateSerial;
                    Spring.Stiffness  = ReadScalar(StiffnessReg, Spring.Stiffness);
                    Spring.Damping    = ReadScalar(DampingReg, Spring.Damping);
                    Spring.Gravity    = ReadScalar(GravityReg, Spring.Gravity);

                    FAnimTask Task;
                    Task.Type      = EAnimTaskType::SpringChain;
                    Task.DepA      = PoseTaskFor(Src);
                    Task.Spring    = &Spring;
                    Task.Alpha     = ReadScalar(AlphaReg, 1.0f);
                    Task.DeltaTime = DeltaTime;
                    Task.BoneA     = RootIdx;
                    Task.BoneB     = TipIdx;
                    if (SceneContext != nullptr)
                    {
                        Task.T = SceneContext->World.GetLocation();
                        Task.R = SceneContext->World.GetRotation();
                        Task.S = SceneContext->World.GetScale();
                    }
                    SetPoseTask(Dst, OutTasks.Add(Task));
                }
                else
                {
                    SetPoseTask(Dst, PoseTaskFor(Src));
                }

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::CopyBone:
            {
                const uint16 Src         = Reader.Read<uint16>();
                const uint16 AlphaReg    = Reader.Read<uint16>();
                const uint16 RotationReg = Reader.Read<uint16>();
                const uint16 TranslReg   = Reader.Read<uint16>();
                const uint16 SourceIdx   = Reader.Read<uint16>();
                const uint16 TargetIdx   = Reader.Read<uint16>();
                const uint16 Dst         = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::CopyBone;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = FVector3(ReadScalar(RotationReg, 1.0f), ReadScalar(TranslReg, 0.0f), 0.0f);
                Task.BoneA = SourceIdx;
                Task.BoneB = TargetIdx;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::LookAt:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 AlphaReg = Reader.Read<uint16>();
                const uint16 TxReg    = Reader.Read<uint16>();
                const uint16 TyReg    = Reader.Read<uint16>();
                const uint16 TzReg    = Reader.Read<uint16>();
                const uint16 BoneIdx  = Reader.Read<uint16>();
                const FVector3 Forward = Reader.Read<FVector3>();
                const float Clamp      = Reader.Read<float>();
                const uint16 Dst      = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::LookAt;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = FVector3(ReadScalar(TxReg, 0.0f), ReadScalar(TyReg, 0.0f), ReadScalar(TzReg, 0.0f));
                Task.S     = Forward;
                Task.Time  = Clamp;
                Task.BoneA = BoneIdx;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::FootIK:
            {
                const uint16 Src        = Reader.Read<uint16>();
                const uint16 AlphaReg   = Reader.Read<uint16>();
                const uint16 OxReg      = Reader.Read<uint16>();
                const uint16 OyReg      = Reader.Read<uint16>();
                const uint16 OzReg      = Reader.Read<uint16>();
                const uint16 NxReg      = Reader.Read<uint16>();
                const uint16 NyReg      = Reader.Read<uint16>();
                const uint16 NzReg      = Reader.Read<uint16>();
                const uint16 AlignReg   = Reader.Read<uint16>();
                const uint16 ThighIdx   = Reader.Read<uint16>();
                const uint16 CalfIdx    = Reader.Read<uint16>();
                const uint16 FootIdx    = Reader.Read<uint16>();
                const FVector3 UpAxis   = Reader.Read<FVector3>();
                const uint16 Dst        = Reader.Read<uint16>();

                const FVector3 Normal(ReadScalar(NxReg, 0.0f), ReadScalar(NyReg, 0.0f), ReadScalar(NzReg, 0.0f));

                FAnimTask Task;
                Task.Type  = EAnimTaskType::FootIK;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = FVector3(ReadScalar(OxReg, 0.0f), ReadScalar(OyReg, 0.0f), ReadScalar(OzReg, 0.0f));
                Task.R     = FQuat(0.0f, Normal.x, Normal.y, Normal.z);
                Task.S     = UpAxis;
                Task.Time  = ReadScalar(AlignReg, 1.0f);
                Task.BoneA = ThighIdx;
                Task.BoneB = CalfIdx;
                Task.BoneC = FootIdx;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::TranslateBone:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 AlphaReg = Reader.Read<uint16>();
                const uint16 XReg     = Reader.Read<uint16>();
                const uint16 YReg     = Reader.Read<uint16>();
                const uint16 ZReg     = Reader.Read<uint16>();
                const uint16 BoneIdx  = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::TranslateBone;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = FVector3(ReadScalar(XReg, 0.0f), ReadScalar(YReg, 0.0f), ReadScalar(ZReg, 0.0f));
                Task.BoneA = BoneIdx;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::GroundTrace:
            {
                const uint16   FootIdx    = Reader.Read<uint16>();
                const FVector3 WorldUpRaw = Reader.Read<FVector3>();
                const float    TraceUp    = Reader.Read<float>();
                const float    TraceDown  = Reader.Read<float>();
                const float    MaxOffset  = Reader.Read<float>();
                const float    SoleHeight = Reader.Read<float>();
                const uint16   LayerMask  = Reader.Read<uint16>();
                const uint16   GateReg    = Reader.Read<uint16>();

                uint16 Dst[9];
                for (uint16& Register : Dst)
                {
                    Register = Reader.Read<uint16>();
                }

                const float UpLength = Math::Length(WorldUpRaw);
                const FVector3 WorldUp = UpLength > 1e-5f ? WorldUpRaw / UpLength : FVector3(0.0f, 1.0f, 0.0f);

                const FVector3 ComponentUp = SceneContext != nullptr ? SceneContext->World.InverseTransformDirection(WorldUp) : WorldUp;

                FVector3 Offset(0.0f);
                FVector3 Normal = ComponentUp;

                const bool bTrace = SceneContext != nullptr &&
                    SceneContext->IsValid() &&
                    ReadScalar(GateReg, 1.0f) > 0.0f &&
                    FootIdx < SceneContext->BoneTransforms->Num() &&
                    (int32)FootIdx < Skeleton->GetNumBones();

                if (bTrace)
                {
                    const FMatrix4 FootGlobal = (*SceneContext->BoneTransforms)[FootIdx] *
                        Math::Inverse(Skeleton->GetBone(FootIdx).InvBindMatrix);

                    const FVector3 FootWorld = SceneContext->World.TransformPosition(FVector3(FootGlobal[3]));

                    SRayCastSettings Ray;
                    Ray.Start     = FootWorld + WorldUp * TraceUp;
                    Ray.End       = FootWorld - WorldUp * TraceDown;
                    Ray.LayerMask = (ECollisionProfiles)LayerMask;
                    Ray.IgnoreEntities.Add(SceneContext->SelfEntity);

                    if (const TOptional<SRayResult> Hit = SceneContext->Scene->CastRay(Ray))
                    {
                        // Measured from the root plane, not the foot, so a swinging foot keeps its animated lift.
                        const float GroundHeight = Math::Dot(Hit->Location - SceneContext->World.GetLocation(), WorldUp) + SoleHeight;
                        const FVector3 WorldOffset = WorldUp * Math::Clamp(GroundHeight, -MaxOffset, MaxOffset);

                        Offset = SceneContext->World.InverseTransformVector(WorldOffset);
                        Normal = Math::Normalize(SceneContext->World.InverseTransformDirection(Hit->Normal));
                    }
                }

                const float Values[9] =
                {
                    Offset.x, Offset.y, Offset.z,
                    Normal.x, Normal.y, Normal.z,
                    ComponentUp.x, ComponentUp.y, ComponentUp.z,
                };

                for (int32 i = 0; i < 9; ++i)
                {
                    if (Dst[i] < NumScalar)
                    {
                        Scalars[Dst[i]] = Values[i];
                    }
                }
                break;
            }

            case EAnimOp::LoadMoveAngle:
            {
                const FVector3 AxisRaw    = Reader.Read<FVector3>();
                const FVector3 ForwardRaw = Reader.Read<FVector3>();
                const float    MinSpeed   = Reader.Read<float>();
                const uint16   Dst        = Reader.Read<uint16>();

                float Angle = 0.0f;

                const float AxisLength    = Math::Length(AxisRaw);
                const float ForwardLength = Math::Length(ForwardRaw);

                if (SceneContext != nullptr && AxisLength > 1e-5f && ForwardLength > 1e-5f)
                {
                    const FVector3 Axis    = AxisRaw / AxisLength;
                    const FVector3 Forward = ForwardRaw / ForwardLength;

                    // Measured in component space, so the angle is the character's own, not the world's.
                    const FVector3 Local = SceneContext->World.InverseTransformDirection(SceneContext->Velocity);
                    const FVector3 Planar = Local - Axis * Math::Dot(Local, Axis);

                    // Standing still has no direction to face, and noise would spin the hips.
                    if (Math::Length(Planar) >= Math::Max(MinSpeed, 1e-4f))
                    {
                        const FVector3 PlanarForward = Math::Normalize(Forward - Axis * Math::Dot(Forward, Axis));
                        const FVector3 Direction     = Math::Normalize(Planar);

                        Angle = Math::Atan2(Math::Dot(Math::Cross(PlanarForward, Direction), Axis),
                                            Math::Dot(PlanarForward, Direction));
                    }
                }

                if (Dst < NumScalar)
                {
                    Scalars[Dst] = Angle;
                }
                break;
            }

            case EAnimOp::AxisRotateBone:
            {
                const uint16   Src      = Reader.Read<uint16>();
                const uint16   AlphaReg = Reader.Read<uint16>();
                const uint16   AngleReg = Reader.Read<uint16>();
                const FVector3 AxisRaw  = Reader.Read<FVector3>();
                const uint16   BoneIdx  = Reader.Read<uint16>();
                const uint16   Dst      = Reader.Read<uint16>();

                const float AxisLength = Math::Length(AxisRaw);
                const FVector3 Axis = AxisLength > 1e-5f ? AxisRaw / AxisLength : FVector3(0.0f, 1.0f, 0.0f);

                FAnimTask Task;
                Task.Type  = EAnimTaskType::BoneTransform;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.R     = Math::AngleAxis(ReadScalar(AngleReg, 0.0f), Axis);
                Task.T     = FVector3(0.0f);
                Task.S     = FVector3(1.0f);
                Task.BoneA = BoneIdx;
                Task.Space = (uint8)AnimPose::EBoneSpace::ComponentSpace;
                Task.Mode  = (uint8)AnimPose::EBoneApplyMode::Add;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::EaseAlpha:
            {
                const EAnimAlphaEasing Easing = (EAnimAlphaEasing)Reader.Read<uint8>();
                const uint16 ValueReg = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();

                if (ValueReg < NumScalar && Dst < NumScalar)
                {
                    Scalars[Dst] = ApplyAlphaEasing(Easing, Scalars[ValueReg]);
                }
                break;
            }

            case EAnimOp::SavePoseSnapshot:
            {
                const uint16 Src     = Reader.Read<uint16>();
                const uint16 Request = Reader.Read<uint16>();
                const uint16 Index   = Reader.Read<uint16>();
                const uint16 Dst     = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type     = EAnimTaskType::SavePoseSnapshot;
                Task.DepA     = PoseTaskFor(Src);
                Task.Snapshot = Index < State.PoseSnapshots.Num() ? &State.PoseSnapshots[Index] : nullptr;
                Task.bCapture = ReadScalar(Request, 0.0f) > 0.5f;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::LoadPoseSnapshot:
            {
                const uint16 Index = Reader.Read<uint16>();
                const uint16 Dst   = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type     = EAnimTaskType::LoadPoseSnapshot;
                Task.Snapshot = Index < State.PoseSnapshots.Num() ? &State.PoseSnapshots[Index] : nullptr;
                SetPoseTask(Dst, OutTasks.Add(Task));

                // A stored pose carries no motion of its own, and its curves were not captured with it.
                SetPoseTags(Dst, FRootMotionDelta(), FEventRange());
                SetPoseSync(Dst, FSyncTag());
                ZeroCurves(Dst);
                break;
            }

            case EAnimOp::Inertialize:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 Request  = Reader.Read<uint16>();
                const uint16 Duration = Reader.Read<uint16>();
                const uint16 Index    = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();

                if (Index >= State.NodeInertializers.Num())
                {
                    SetPoseTask(Dst, PoseTaskFor(Src));
                    SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                    SetPoseSync(Dst, SyncOf(Src));
                    CopyCurves(Dst, Src);
                    break;
                }

                FAnimInertializer& Inert = State.NodeInertializers[Index];
                const float RequestValue = ReadScalar(Request, 0.0f);

                // Missed updates mean a skipped state, so its blend counts as over and its request as already seen.
                if (Inert.LastUpdate + 1 != State.UpdateSerial)
                {
                    Inert.bActive     = false;
                    Inert.PrevRequest = RequestValue;
                }
                Inert.LastUpdate = State.UpdateSerial;

                // Rising edge, so holding the request high smooths once instead of every frame.
                const bool bStart = RequestValue > 0.5f && Inert.PrevRequest <= 0.5f;
                Inert.PrevRequest = RequestValue;

                if (bStart)
                {
                    Inert.Duration = Math::Max(ReadScalar(Duration, 0.2f), 0.0f);
                    Inert.bActive  = Inert.Duration > 1e-5f;
                    Inert.Elapsed  = 0.0f;
                }

                FAnimTask Task;
                Task.Type      = EAnimTaskType::Inertialize;
                Task.DepA      = PoseTaskFor(Src);
                Task.Inert     = &Inert;
                Task.bCapture  = bStart;
                Task.bApply    = Inert.bActive;
                Task.Time      = Inert.Elapsed;
                Task.DeltaTime = DeltaTime;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                InertializeCurves(Inert, Dst, bStart);

                if (Inert.bActive)
                {
                    Inert.Elapsed += DeltaTime;
                    if (Inert.Elapsed >= Inert.Duration)
                    {
                        Inert.bActive = false;
                    }
                }
                break;
            }

            case EAnimOp::DeadBlend:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 Request  = Reader.Read<uint16>();
                const uint16 Duration = Reader.Read<uint16>();
                const uint16 HalfLife = Reader.Read<uint16>();
                const uint16 Index    = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();

                if (Index >= State.DeadBlends.Num())
                {
                    SetPoseTask(Dst, PoseTaskFor(Src));
                    SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                    SetPoseSync(Dst, SyncOf(Src));
                    CopyCurves(Dst, Src);
                    break;
                }

                FAnimDeadBlend& Dead = State.DeadBlends[Index];
                const float RequestValue = ReadScalar(Request, 0.0f);

                if (Dead.LastUpdate + 1 != State.UpdateSerial)
                {
                    Dead.bActive     = false;
                    Dead.PrevRequest = RequestValue;
                }
                Dead.LastUpdate = State.UpdateSerial;

                const bool bStart = RequestValue > 0.5f && Dead.PrevRequest <= 0.5f;
                Dead.PrevRequest = RequestValue;

                if (bStart)
                {
                    Dead.Duration = Math::Max(ReadScalar(Duration, 0.2f), 0.0f);
                    Dead.HalfLife = Math::Max(ReadScalar(HalfLife, 0.1f), 0.0f);
                    Dead.bActive  = Dead.Duration > 1e-5f;
                    Dead.Elapsed  = 0.0f;
                }

                FAnimTask Task;
                Task.Type      = EAnimTaskType::DeadBlend;
                Task.DepA      = PoseTaskFor(Src);
                Task.Dead      = &Dead;
                Task.bCapture  = bStart;
                Task.bApply    = Dead.bActive;
                Task.Time      = Dead.Elapsed;
                Task.DeltaTime = DeltaTime;
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                InertializeCurves(Dead, Dst, bStart);

                if (Dead.bActive)
                {
                    Dead.Elapsed += DeltaTime;
                    if (Dead.Elapsed >= Dead.Duration)
                    {
                        Dead.bActive = false;
                    }
                }
                break;
            }

            case EAnimOp::ApplyAdditive:
            {
                const uint16 Base  = Reader.Read<uint16>();
                const uint16 Delta = Reader.Read<uint16>();
                const uint16 Alpha = Reader.Read<uint16>();
                const uint16 Dst   = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::ApplyAdditive;
                Task.DepA  = PoseTaskFor(Base);
                Task.DepB  = PoseTaskFor(Delta);
                Task.Alpha = ReadScalar(Alpha, 0.0f);
                SetPoseTask(Dst, OutTasks.Add(Task));

                SetPoseTags(Dst, DeltaOf(Base),
                            MixEvents(EventsOf(Base), 1.0f, EventsOf(Delta), Math::Clamp(Task.Alpha, 0.0f, 1.0f), false));
                SetPoseSync(Dst, SyncOf(Base));
                AddCurves(Dst, Base, Delta, Math::Clamp(Task.Alpha, 0.0f, 1.0f));
                break;
            }

            case EAnimOp::EnterStateMachine:
            {
                const uint16 SmIdx     = Reader.Read<uint16>();
                const uint16 NumRanges = Reader.Read<uint16>();
                const SIZE_T Table     = Instruction.Extra;
                const SIZE_T StatesEnd = Plan.Jumps[(int32)Table];

                // Anything that does not line up falls through and runs every state in order, which is always correct.
                if (NumRanges == 0 || !MachineIsValid(SmIdx) ||
                    NumRanges != Graph->StateMachines[SmIdx].StatePoseRegisters.Num() ||
                    Pc > StatesEnd || StatesEnd > NumOps)
                {
                    break;
                }

                bool bRangesValid = true;
                for (int32 StateIndex = 0; StateIndex < NumRanges && bRangesValid; ++StateIndex)
                {
                    const SIZE_T Begin = StateCodeOffset(Table, StateIndex, false);
                    const SIZE_T End   = StateCodeOffset(Table, StateIndex, true);
                    bRangesValid = Begin >= Pc && Begin <= End && End <= StatesEnd;
                }
                if (!bRangesValid)
                {
                    break;
                }

                const FAnimGraphStateMachine& SM = Graph->StateMachines[SmIdx];
                const int32 Current = Math::Clamp((int32)State.StateSlots[SM.CurrentStateSlot], 0, (int32)NumRanges - 1);

                FMachineFrame Frame;
                Frame.SmIdx     = SmIdx;
                Frame.ReturnAt  = StateCodeOffset(Table, Current, true);
                Frame.StatesEnd = StatesEnd;
                Frame.Table     = Table;
                MachineFrames.Add(Frame);

                Pc = (uint32)StateCodeOffset(Table, Current, false);
                break;
            }

            case EAnimOp::EvalStateMachine:
            {
                const uint16 SmIdx = Reader.Read<uint16>();
                const uint16 Dst   = Reader.Read<uint16>();

                if (SmIdx >= Graph->StateMachines.Num() || Dst >= NumPose)
                {
                    break;
                }

                const FAnimGraphStateMachine& SM = Graph->StateMachines[SmIdx];
                const int32 NumStates = SM.StatePoseRegisters.Num();

                FAnimTask RefTask;
                RefTask.Type = EAnimTaskType::ReferencePose;

                if (NumStates == 0)
                {
                    SetPoseTask(Dst, OutTasks.Add(RefTask));
                    SetPoseTags(Dst, FRootMotionDelta(), FEventRange());
                    SetPoseSync(Dst, FSyncTag());
                    ZeroCurves(Dst);
                    break;
                }

                // Out-of-range slot = corrupt/version-mismatched bytecode; fall back to bind pose.
                if (!MachineIsValid(SmIdx))
                {
                    SetPoseTask(Dst, OutTasks.Add(RefTask));
                    SetPoseTags(Dst, FRootMotionDelta(), FEventRange());
                    SetPoseSync(Dst, FSyncTag());
                    ZeroCurves(Dst);
                    break;
                }

                FAnimInertializer& Inert = State.Inertializers[SmIdx];

                const FMachineDecision Decision = Decisions[SmIdx].bValid ? Decisions[SmIdx] : DecideTransition(SmIdx);
                Decisions[SmIdx].bValid = false;
                Inert.LastUpdate = State.UpdateSerial;

                int32 Current = Decision.Current;
                int32 From    = Decision.From;
                const bool bStart = Decision.bStart;

                const uint16 CurReg = SM.StatePoseRegisters[Current];

                if (CurReg >= NumPose)
                {
                    SetPoseTask(Dst, OutTasks.Add(RefTask));
                    SetPoseTags(Dst, FRootMotionDelta(), FEventRange());
                    SetPoseSync(Dst, FSyncTag());
                    ZeroCurves(Dst);
                    From = -1;
                }
                else
                {
                    // An interrupt re-captures from the currently-shown pose, so velocity stays continuous.
                    if (bStart)
                    {
                        Inert.bActive = Inert.Duration > 1e-5f;
                        Inert.Elapsed = 0.0f;
                    }

                    FAnimTask Task;
                    Task.Type      = EAnimTaskType::Inertialize;
                    Task.DepA      = PoseTaskFor(CurReg);
                    Task.Inert     = &Inert;
                    Task.bCapture  = bStart;
                    Task.bApply    = Inert.bActive;
                    Task.Time      = Inert.Elapsed; // pre-advance, so the offset decays from this frame's time
                    Task.DeltaTime = DeltaTime;
                    SetPoseTask(Dst, OutTasks.Add(Task));

                    // Only the target branch survives, so inactive states' tags are never propagated.
                    SetPoseTags(Dst, DeltaOf(CurReg), EventsOf(CurReg));
                    SetPoseSync(Dst, SyncOf(CurReg));
                    CopyCurves(Dst, CurReg);
                    InertializeCurves(Inert, Dst, bStart);

                    if (Inert.bActive)
                    {
                        Inert.Elapsed += DeltaTime;
                        if (Inert.Elapsed >= Inert.Duration)
                        {
                            Inert.bActive = false;
                            From = -1;
                        }
                    }
                    else
                    {
                        From = -1;
                    }
                }

                State.StateSlots[SM.CurrentStateSlot]  = (float)Current;
                State.StateSlots[SM.FromStateSlot]     = (float)From;
                State.StateSlots[SM.TimeInStateSlot]   = bStart ? 0.0f : State.StateSlots[SM.TimeInStateSlot] + DeltaTime;

                // Inactive states hold their clocks at zero, so a finished play-once replays on re-entry.
                const int32 NumClockRanges = Math::Min(SM.StateClockSlotFirst.Num(), SM.StateClockSlotEnd.Num());
                const uint16 NumClockSlots = (uint16)SM.ClockSlots.Num();
                const int32 NumChildRanges = Math::Min(SM.StateChildMachineFirst.Num(), SM.StateChildMachineEnd.Num());

                for (int32 StateIndex = 0; StateIndex < NumStates; ++StateIndex)
                {
                    if (StateIndex == Current)
                    {
                        continue;
                    }

                    // A machine under an inactive state is held at its entry, so re-entering restarts it.
                    if (StateIndex < NumChildRanges)
                    {
                        const uint16 ChildEnd = Math::Min(SM.StateChildMachineEnd[StateIndex], (uint16)Graph->StateMachines.Num());
                        for (uint16 ChildIndex = SM.StateChildMachineFirst[StateIndex]; ChildIndex < ChildEnd; ++ChildIndex)
                        {
                            const FAnimGraphStateMachine& Child = Graph->StateMachines[ChildIndex];
                            if (!Child.bResetOnEntry)
                            {
                                continue;
                            }

                            if (Child.CurrentStateSlot < NumState) { State.StateSlots[Child.CurrentStateSlot] = (float)Child.EntryState; }
                            if (Child.FromStateSlot < NumState)    { State.StateSlots[Child.FromStateSlot] = -1.0f; }
                            if (Child.TimeInStateSlot < NumState)  { State.StateSlots[Child.TimeInStateSlot] = 0.0f; }

                            if (ChildIndex < State.Inertializers.Num())
                            {
                                State.Inertializers[ChildIndex].bActive = false;
                            }
                        }
                    }

                    if (StateIndex >= NumClockRanges)
                    {
                        continue;
                    }

                    const uint16 RangeEnd = Math::Min(SM.StateClockSlotEnd[StateIndex], NumClockSlots);
                    for (uint16 Index = SM.StateClockSlotFirst[StateIndex]; Index < RangeEnd; ++Index)
                    {
                        const uint16 Slot = SM.ClockSlots[Index];
                        if (Slot < NumState)
                        {
                            State.StateSlots[Slot] = 0.0f;
                        }
                    }
                }
                break;
            }

            case EAnimOp::BoneTransform:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 AlphaReg = Reader.Read<uint16>();
                const uint16 BoneIdx  = Reader.Read<uint16>();
                const uint16 SpaceReg = Reader.Read<uint16>();
                const uint16 ModeReg  = Reader.Read<uint16>();
                const FVector3 T      = Reader.Read<FVector3>();
                const FQuat R         = Reader.Read<FQuat>();
                const FVector3 S      = Reader.Read<FVector3>();
                const uint16 Dst      = Reader.Read<uint16>();

                const EBoneTransformSpace Space = Detail::ReadEnumReg<EBoneTransformSpace>(Scalars, NumScalar, SpaceReg, (int32)EBoneTransformSpace::ComponentSpace);
                const EBoneTransformMode  Mode  = Detail::ReadEnumReg<EBoneTransformMode>(Scalars, NumScalar, ModeReg, (int32)EBoneTransformMode::Replace);

                FAnimTask Task;
                Task.Type  = EAnimTaskType::BoneTransform;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = T;
                Task.R     = R;
                Task.S     = S;
                Task.BoneA = BoneIdx;
                Task.Space = (uint8)(Space == EBoneTransformSpace::LocalBone ? AnimPose::EBoneSpace::LocalBone : AnimPose::EBoneSpace::ComponentSpace);
                Task.Mode  = (uint8)(Mode == EBoneTransformMode::Add ? AnimPose::EBoneApplyMode::Add : AnimPose::EBoneApplyMode::Replace);
                SetPoseTask(Dst, OutTasks.Add(Task));
                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::TwoBoneIK:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 AlphaReg = Reader.Read<uint16>();
                const uint16 TX       = Reader.Read<uint16>();
                const uint16 TY       = Reader.Read<uint16>();
                const uint16 TZ       = Reader.Read<uint16>();
                const uint16 RootIdx  = Reader.Read<uint16>();
                const uint16 MidIdx   = Reader.Read<uint16>();
                const uint16 EndIdx   = Reader.Read<uint16>();
                const FVector3 Pole   = Reader.Read<FVector3>();
                const uint16 Dst      = Reader.Read<uint16>();

                FAnimTask Task;
                Task.Type  = EAnimTaskType::TwoBoneIK;
                Task.DepA  = PoseTaskFor(Src);
                Task.Alpha = ReadScalar(AlphaReg, 1.0f);
                Task.T     = FVector3(ReadScalar(TX, 0.0f), ReadScalar(TY, 0.0f), ReadScalar(TZ, 0.0f));
                Task.S     = Pole;
                Task.BoneA = RootIdx;
                Task.BoneB = MidIdx;
                Task.BoneC = EndIdx;
                SetPoseTask(Dst, OutTasks.Add(Task));
                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::Output:
            {
                const uint16 Src = Reader.Read<uint16>();
                OutTasks.OutputTask = PoseTaskFor(Src);

                RootMotionInOut.Delta = DeltaOf(Src);

                const float* OutputCurves = CurvesOf(Src);
                if (OutputCurves != nullptr && State.CurveValues.Num() == NumCurves)
                {
                    Memory::Memcpy(State.CurveValues.GetData(), OutputCurves, NumCurves * sizeof(float));
                }

                // A root-motion driven branch moves the entity, so the pose itself must stay centered.
                OutTasks.bLockRoot = RootMotionInOut.Mode == ERootMotionLockMode::ForceLock ||
                                     (bExtractRootMotion && RootMotionInOut.Delta.bHasMotion);
                OutTasks.RootBoneIndex = RootMotionInOut.RootBoneIndex;

                if (OutEvents != nullptr)
                {
                    const FEventRange Surviving = EventsOf(Src);
                    for (int32 i = Surviving.Start; i < Surviving.End && i < (uint16)EventScratch.Num(); ++i)
                    {
                        if (EventScratch[i].Weight > 0.01f)
                        {
                            OutEvents->Add(EventScratch[i]);
                        }
                    }
                }

                Pc = NumOps;
                break;
            }

            case EAnimOp::Forward:
            {
                const uint16 Src = Reader.Read<uint16>();
                const uint16 Dst = Reader.Read<uint16>();
                SetPoseTask(Dst, PoseTaskFor(Src));
                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);
                break;
            }

            case EAnimOp::GetCurve:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 CurveIdx = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();

                if (Dst < NumScalar)
                {
                    const float* SrcCurves = CurvesOf(Src);
                    Scalars[Dst] = (SrcCurves != nullptr && CurveIdx < NumCurves) ? SrcCurves[CurveIdx] : 0.0f;
                }
                break;
            }

            case EAnimOp::SetCurve:
            {
                const uint16 Src      = Reader.Read<uint16>();
                const uint16 CurveIdx = Reader.Read<uint16>();
                const uint16 ValueReg = Reader.Read<uint16>();
                const uint16 Dst      = Reader.Read<uint16>();

                // The destination register forwards the source's task and tags untouched, so a curve override is free.
                SetPoseTask(Dst, PoseTaskFor(Src));
                SetPoseTags(Dst, DeltaOf(Src), EventsOf(Src));
                SetPoseSync(Dst, SyncOf(Src));
                CopyCurves(Dst, Src);

                float* DstCurves = CurvesOf(Dst);
                if (DstCurves != nullptr && CurveIdx < NumCurves)
                {
                    DstCurves[CurveIdx] = ReadScalar(ValueReg, 0.0f);
                }
                break;
            }

            case EAnimOp::EvalSlot:
            {
                const uint16 SlotIdx = Reader.Read<uint16>();
                const uint16 Src     = Reader.Read<uint16>();
                const uint16 Dst     = Reader.Read<uint16>();

                int16 Current = PoseTaskFor(Src);
                FRootMotionDelta CurrentDelta = DeltaOf(Src);
                FEventRange CurrentEvents = EventsOf(Src);
                const FSyncTag SrcSync = SyncOf(Src);
                CopyCurves(Dst, Src);

                thread_local TVector<FAnimMontageSlotContribution> Contributions;
                Contributions.Reset();

                if (Montages != nullptr && SlotIdx < Graph->SlotNames.Num())
                {
                    Montages->GatherSlot(Graph->SlotNames[SlotIdx], Contributions);
                }

                for (const FAnimMontageSlotContribution& Contribution : Contributions)
                {
                    if (Contribution.Clip == nullptr)
                    {
                        continue;
                    }

                    const float Alpha = Math::Clamp(Contribution.Weight, 0.0f, 1.0f);
                    const bool bAdditive = Contribution.Clip->IsAdditive();

                    FAnimTask Sample;
                    Sample.Type = EAnimTaskType::SampleClip;
                    Sample.Clip = Contribution.Clip;
                    Sample.Time = Contribution.ClipTime;
                    const int16 SampleTask = OutTasks.Add(Sample);

                    // An additive montage layers onto the slot's input instead of blending away from it.
                    FAnimTask Combine;
                    Combine.Type  = bAdditive ? EAnimTaskType::ApplyAdditive : EAnimTaskType::Blend;
                    Combine.DepA  = Current;
                    Combine.DepB  = SampleTask;
                    Combine.Alpha = Alpha;
                    Current = OutTasks.Add(Combine);

                    // A montage curve whose name the graph does not carry has no slot to land in.
                    float* DstCurves = CurvesOf(Dst);
                    const FAnimGraphClipCurveMap* MontageCurveMap = DstCurves != nullptr ? DynamicClipCurveMapFor(Contribution.Clip) : nullptr;
                    if (MontageCurveMap != nullptr)
                    {
                        const TVector<FAnimationCurve>& Curves = Contribution.Clip->GetCurves();
                        const int32 Count = Math::Min(Curves.Num(), MontageCurveMap->Slots.Num());
                        for (int32 i = 0; i < Count; ++i)
                        {
                            const int32 Slot = MontageCurveMap->Slots[i];
                            if (Slot != Constants::kIndexNone)
                            {
                                const float Value = Curves[i].Curve.Evaluate(Contribution.ClipTime);
                                DstCurves[Slot] += bAdditive ? Value * Alpha : (Value - DstCurves[Slot]) * Alpha;
                            }
                        }
                    }

                    if (bExtractRootMotion && Contribution.bRootMotion && !bAdditive &&
                        Contribution.Clip->bEnableRootMotion && !Contribution.Clip->bLockRootMotion)
                    {
                        FRootMotionDelta MontageDelta;
                        if (Contribution.ClipTime != Contribution.PrevClipTime)
                        {
                            MontageDelta = RootMotion::ExtractRootDelta(Contribution.Clip, Skeleton,
                                                                        RootMotionInOut.RootBoneIndex,
                                                                        Contribution.PrevClipTime, Contribution.ClipTime,
                                                                        Contribution.bLooping, Contribution.Clip->GetDuration());
                        }
                        MontageDelta.bHasMotion = true;
                        CurrentDelta = RootMotion::BlendRootMotion(CurrentDelta, MontageDelta, Alpha);
                    }

                    if (!bAdditive)
                    {
                        CurrentEvents = MixEvents(CurrentEvents, 1.0f - Alpha, FEventRange(), 0.0f, true);
                    }
                }

                SetPoseTask(Dst, Current);
                SetPoseTags(Dst, CurrentDelta, CurrentEvents);
                SetPoseSync(Dst, SrcSync);
                break;
            }

            default:
            {
                // Unknown opcode, so the stream is corrupt or version-mismatched.
                Pc = NumOps;
                break;
            }
            }
        }


        // A graph with no Output still yields a bind pose, so the mesh never keeps stale matrices.
        if (OutTasks.OutputTask == FAnimTask::NoTask)
        {
            FAnimTask Ref;
            Ref.Type = EAnimTaskType::ReferencePose;
            OutTasks.OutputTask = OutTasks.Add(Ref);
        }
    }

    void FAnimationGraphVM::BuildTasks(const CAnimationGraph* Graph, FSkeletonResource* Skeleton, float DeltaTime, FAnimGraphVMState& State, FAnimTaskList& OutTasks, FAnimGraphRootMotion& RootMotionInOut, TVector<FAnimNotifyEvent>* OutEvents, const FAnimMontagePlayer* Montages, const FAnimGraphSceneContext* SceneContext)
    {
        RunGraph(Graph, Graph->Plan, Skeleton, DeltaTime, State, OutTasks, RootMotionInOut, OutEvents, Montages, SceneContext);
    }

    void FAnimationGraphVM::BuildTasks(const CAnimationGraph* Graph, const FAnimGraphPlan& Plan, FSkeletonResource* Skeleton, float DeltaTime, FAnimGraphVMState& State, FAnimTaskList& OutTasks, FAnimGraphRootMotion& RootMotionInOut, TVector<FAnimNotifyEvent>* OutEvents, const FAnimMontagePlayer* Montages, const FAnimGraphSceneContext* SceneContext)
    {
        RunGraph(Graph, Plan, Skeleton, DeltaTime, State, OutTasks, RootMotionInOut, OutEvents, Montages, SceneContext);
    }

    void FAnimationGraphVM::BuildRecord(const CAnimationGraph* Graph, const FAnimGraphPlan& Plan, FSkeletonResource* Skeleton, float DeltaTime, FAnimGraphVMState& State, FAnimTaskRecord& OutRecord, FAnimTaskList* CapturedTasks, FAnimGraphRootMotion& RootMotionInOut, TVector<FAnimNotifyEvent>* OutEvents, const FAnimMontagePlayer* Montages, const FAnimGraphSceneContext* SceneContext)
    {
        FRecordSink Sink(OutRecord, CapturedTasks);
        RunGraph(Graph, Plan, Skeleton, DeltaTime, State, Sink, RootMotionInOut, OutEvents, Montages, SceneContext);
        Sink.Finish();
    }
}
