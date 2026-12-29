#include "RuntimePCH.h"
#include "NetReplicationGraph.h"
#include "World/ECS/Registry.h"

#include "Core/Profiler/Profile.h"
#include "TaskSystem/TaskSystem.h"
#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Net/NetGUID.h"
#include "World/Net/NetInterpolation.h"
#include "Net/NetReplication.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina::NetGraph
{
    // Deterministic viewpoint anchor pick for a connection owning more than one record, independent of extract order.
    static bool IsBetterViewpointAnchor(const FNetExtract& Out, uint32 CandidateRec, uint32 CurrentRec)
    {
        const bool bCandidateCharacter = (Out.Flags[CandidateRec] & NETREC_Character) != 0;
        const bool bCurrentCharacter   = (Out.Flags[CurrentRec]   & NETREC_Character) != 0;
        if (bCandidateCharacter != bCurrentCharacter)
        {
            return bCandidateCharacter;
        }
        return Out.Guid[CandidateRec] < Out.Guid[CurrentRec];
    }

    void BuildExtract(ECS::FRegistry& Registry, FNetExtract& Out, THashMap<uint32, uint32>& OutOwnerToRecord)
    {
        LUMINA_PROFILE_SCOPE();
        Out.Reset();
        OutOwnerToRecord.Reset();

        // Every replicating entity needs a record whether or not it streams a transform.
        auto View   = Registry.View<ECS::Read<SNetworkComponent>>();
        const TSpan<const ECS::FEntity> DenseSlots = View.GetDenseEntities();
        const uint32 N = static_cast<uint32>(DenseSlots.Num());

        const uint32 NumThreads = Jobs::IsRuntimeRunning() ? Jobs::GetNumThreadSlots() : 1u;
        if (static_cast<uint32>(Out.Threads.Num()) < NumThreads)
        {
            Out.Threads.SetNum(NumThreads);
        }
        for (FNetExtractThread& T : Out.Threads)
        {
            T.Reset();
        }

        auto NetStorage   = Registry.GetStorage<SNetworkComponent>();
        auto RepStorage   = Registry.GetStorage<FRepTransform>();
        // Every entity has a transform, so joining the universal pool would be a regression.
        auto TformStorage = Registry.GetStorage<STransformComponent>();
        auto ControllerStorage = Registry.GetStorage<SCharacterControllerComponent>();
        auto MovementStorage   = Registry.GetStorage<SCharacterMovementComponent>();

        if (N > 0)
        {
            LUMINA_PROFILE_SECTION("Extract::Parallel");
            Jobs::ParallelFor(N, [&](const Jobs::FRange& Range)
            {
                FNetExtractThread& L = Out.Threads[Range.Thread];
                for (uint32 i = Range.Start; i < Range.End; ++i)
                {
                    const ECS::FEntity E = DenseSlots.GetData()[i];
                    const SNetworkComponent& Net = NetStorage.Read(E);

                    // A static-but-stateful or purely logical entity must still spawn and replicate.
                    if (!Net.bReplicates || !Net.bNetLoadOnClient)
                    {
                        continue;
                    }

                    const bool bMovement = Net.bReplicatesMovement && RepStorage.Contains(E);

                    uint8 Flags = NETREC_None;
                    if (Net.bAlwaysRelevant)                       { Flags |= NETREC_AlwaysRelevant; }
                    if (Net.NetGUID.Value >= NetGUID_DynamicStart) { Flags |= NETREC_Dynamic; }

                    // With no transform it cannot be placed in the AOI grid, so it must be always relevant.
                    if (!TformStorage.Contains(E))
                    {
                        if (!Net.bAlwaysRelevant)
                        {
                            continue;
                        }
                        L.Guid.Add(Net.NetGUID.Value);
                        L.Pos.Emplace(0.0f);
                        L.WorldPos.Emplace(0.0f);
                        L.Rot.Add(NetQuantize::FQuantizedQuat::FromQuat(FQuat::Identity()));
                        L.Scale.Add(NetQuantize::FQuantizedVector::FromVector(FVector3(1.0f), NetQuantize::ScaleQuantum));
                        L.OwnerConn.Add(Net.OwningConnectionId);
                        L.Flags.Add(Flags);
                        L.Pitch.Add(0);
                        L.MoveState.Add(0);
                        L.Seq.Emplace();
                        continue;
                    }

                    const STransformComponent& T = TformStorage.Read(E);

                    // Must match the parent-NetGUID gate in WriteEntityComponents.
                    const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(E);
                    const bool bNetParent = Parent != ECS::NullEntity && Net::ParentReplicates(Registry, Parent);
                    FVector3 Pos;
                    FQuat    Rot;
                    FVector3 Scale;
                    if (bNetParent)
                    {
                        Pos   = T.GetLocation();
                        Rot   = T.GetRotation();
                        Scale = T.GetScale();
                    }
                    else
                    {
                        const FTransform World = ECS::Utils::ComputeWorldTransform(Registry, E);
                        Pos   = World.GetLocation();
                        Rot   = World.GetRotation();
                        Scale = World.GetScale();
                    }

                    const NetQuantize::FQuantizedVector QPos   = NetQuantize::FQuantizedVector::FromVector(Pos);
                    const NetQuantize::FQuantizedQuat   QRot   = NetQuantize::FQuantizedQuat::FromQuat(Rot);
                    const NetQuantize::FQuantizedVector QScale = NetQuantize::FQuantizedVector::FromVector(Scale, NetQuantize::ScaleQuantum);

                    // Other players see where a character looks and whether it crouches or jumps, so those move the record like its pose does.
                    int8 Pitch = 0;
                    uint8 MoveState = 0;
                    if (ControllerStorage.Contains(E))
                    {
                        Pitch = QuantizeViewPitch(ControllerStorage.Get(E).LookInput.y);
                        if (const SCharacterMovementComponent* Movement = MovementStorage.TryGet(E))
                        {
                            MoveState = FNetCharacterMoveState::Pack(Movement->bIsCrouched, Movement->JumpCount);
                        }
                        Flags |= NETREC_Character;
                    }

                    // A non-movement entity's pose only ever rides the spawn baseline, so it skips this gate.
                    FNetChangeSeq Seq;
                    if (bMovement)
                    {
                        FRepTransform& Rep = RepStorage.Get(E);
                        const bool bCharacterChanged = (Flags & NETREC_Character) && (Pitch != Rep.LastSentPitch || MoveState != Rep.LastSentMoveState);
                        if (!Rep.bSendCacheValid || QPos != Rep.LastSentPos || QRot != Rep.LastSentRot || bCharacterChanged) { ++Rep.ChangeSeq.Pose; }
                        if (!Rep.bSendCacheValid || QScale != Rep.LastSentScale)                                         { ++Rep.ChangeSeq.Scale; }
                        Seq = Rep.ChangeSeq;
                        Rep.LastSentPitch   = Pitch;
                        Rep.LastSentMoveState = MoveState;
                        Rep.LastSentPos     = QPos;
                        Rep.LastSentRot     = QRot;
                        Rep.LastSentScale   = QScale;
                        Rep.bSendCacheValid = true;
                        Flags |= NETREC_Movement;
                    }

                    L.Guid.Add(Net.NetGUID.Value);
                    L.Pos.Add(Pos);                       // LOCAL -> wire
                    L.WorldPos.Add(bNetParent ? ECS::Utils::ComputeWorldTransform(Registry, E).GetLocation() : Pos);
                    L.Rot.Add(QRot);
                    L.Scale.Add(QScale);
                    L.OwnerConn.Add(Net.OwningConnectionId);
                    L.Flags.Add(Flags);
                    L.Pitch.Add(Pitch);
                    L.MoveState.Add(MoveState);
                    L.Seq.Add(Seq);
                }
            }, 256);
        }

        // The cost is the BuildExtract zone minus its parallel child.
        uint32 Total = 0;
        for (uint32 t = 0; t < NumThreads; ++t) { Total += static_cast<uint32>(Out.Threads[t].Guid.Num()); }
        Out.Guid.Reserve(Total); 
        Out.Pos.Reserve(Total); 
        Out.WorldPos.Reserve(Total); 
        Out.Rot.Reserve(Total);
        Out.Scale.Reserve(Total);
        Out.OwnerConn.Reserve(Total);
        Out.Flags.Reserve(Total);
        Out.Pitch.Reserve(Total);
        Out.MoveState.Reserve(Total);
        Out.Seq.Reserve(Total);

        for (uint32 t = 0; t < NumThreads; ++t)
        {
            FNetExtractThread& L = Out.Threads[t];
            const uint32 LN = static_cast<uint32>(L.Guid.Num());
            for (uint32 i = 0; i < LN; ++i)
            {
                const uint32 Rec = static_cast<uint32>(Out.Guid.Num());
                Out.Guid.Add(L.Guid[i]);
                Out.Pos.Add(L.Pos[i]);
                Out.WorldPos.Add(L.WorldPos[i]);
                Out.Rot.Add(L.Rot[i]);
                Out.Scale.Add(L.Scale[i]);
                Out.OwnerConn.Add(L.OwnerConn[i]);
                Out.Flags.Add(L.Flags[i]);
                Out.Pitch.Add(L.Pitch[i]);
                Out.MoveState.Add(L.MoveState[i]);
                Out.Seq.Add(L.Seq[i]);
                if (L.OwnerConn[i] != 0)
                {
                    uint32* Existing = OutOwnerToRecord.Find(L.OwnerConn[i]);
                    if (!Existing || IsBetterViewpointAnchor(Out, Rec, *Existing))
                    {
                        OutOwnerToRecord[L.OwnerConn[i]] = Rec;
                    }
                }
            }
        }

        // The total replicating-entity count, the dominant driver of every per-tick replication cost.
        LUMINA_PROFILE_VALUE("Net/ExtractRecords", Out.Num());
    }

    void BuildGrid(const FNetExtract& Extract, const SDefaultWorldSettings& Settings, FNetGrid& Grid)
    {
        LUMINA_PROFILE_SCOPE();
        const float Half = Settings.WorldHalfExtent;
        float Cell = Math::Max(Settings.GridCellSize, 1.0f);
        const float Dim = Math::Ceil((2.0f * Half) / Cell);
        if (Dim > static_cast<float>(FNetGrid::MaxDim))
        {
            Cell = (2.0f * Half) / static_cast<float>(FNetGrid::MaxDim);
            LOG_WARN_ONCE("Net relevancy grid would need {} cells per axis, widening cells to {} to stay at {}", Dim, Cell, FNetGrid::MaxDim);
        }
        Grid.Origin   = FVector3(-Half, 0.0f, -Half);
        Grid.CellSize = Cell;
        Grid.DimX     = Math::Max(static_cast<int32>(Math::Min(Dim, static_cast<float>(FNetGrid::MaxDim))), 1);
        Grid.DimZ     = Grid.DimX;

        const int32  NumCells = Grid.NumCells();
        const uint32 N        = Extract.Num();

        // A counting sort, so count, prefix-sum, then scatter.
        Grid.CellStart.Init(0, NumCells + 1);
        Grid.SortedRecords.SetNum(N);
        Grid.SortedWorldPos.SetNum(N);
        Grid.SortedFlags.SetNum(N);
        Grid.SortedGuid.SetNum(N);

        for (uint32 i = 0; i < N; ++i)
        {
            int32 cx, cz;
            Grid.CellCoords(Extract.WorldPos[i], cx, cz);
            ++Grid.CellStart[Grid.CellIndex(cx, cz) + 1];
        }
        for (int32 c = 0; c < NumCells; ++c)
        {
            Grid.CellStart[c + 1] += Grid.CellStart[c];
        }

        // Scatter with a per-cell cursor.
        TVector<int32>& Cursor = Grid.Cursor;
        Cursor.SetNum(NumCells);
        for (int32 c = 0; c < NumCells; ++c) { Cursor[c] = Grid.CellStart[c]; }
        for (uint32 i = 0; i < N; ++i)
        {
            int32 cx, cz;
            Grid.CellCoords(Extract.WorldPos[i], cx, cz);
            const int32 c   = Grid.CellIndex(cx, cz);
            const int32 Dst = Cursor[c]++;
            Grid.SortedRecords[Dst]  = i;
            Grid.SortedWorldPos[Dst] = Extract.WorldPos[i]; // duplicate in cell order for the hot AOI scan
            Grid.SortedFlags[Dst]    = Extract.Flags[i];
            Grid.SortedGuid[Dst]     = Extract.Guid[i];
        }
    }

    float TierPeriod(ENetLODTier Tier, const SDefaultWorldSettings& Settings)
    {
        const float Rate = Tier == ENetLODTier::Mid ? Settings.TierMidRate : Tier == ENetLODTier::Far ? Settings.TierFarRate : 0.0f;
        return Rate > 0.0f ? 1.0f / Rate : 0.0f;
    }

    bool IsTransformDue(const FRelevantEntry& Entry, const FNetChangeSeq& Current, bool bForceBaseline,
        const SDefaultWorldSettings& Settings, bool& bOutScale)
    {
        const bool bScaleChanged = Current.Scale != Entry.SentSeq.Scale;
        const bool bChanged      = bScaleChanged || Current.Pose != Entry.SentSeq.Pose;
        const bool bBaseline     = bForceBaseline || Entry.bNeedsBaseline;

        // A pose not sent for a whole keyframe interval goes again, which heals a lost final update.
        const bool bRefresh = Settings.TransformKeyframeInterval > 0.0f && Entry.TimeSinceSent >= Settings.TransformKeyframeInterval;

        // Near sends every changed tick, Mid and Far throttle to tier rate, and a baseline bypasses.
        const float Period  = TierPeriod(Entry.Tier, Settings);
        const bool bCadence = (Period <= 0.0f) || (Entry.TimeSinceSent >= Period);

        bOutScale = bScaleChanged || bBaseline || bRefresh;
        return bBaseline || bRefresh || (bChanged && bCadence);
    }

    ENetLODTier TierForDistanceSq(float DistSq, const SDefaultWorldSettings& Settings)
    {
        const float Leave = Settings.AOILeaveRadius;
        if (DistSq > Leave * Leave) { return ENetLODTier::Cull; }
        const float Near = Settings.TierNearDistance;
        if (DistSq <= Near * Near) { return ENetLODTier::Near; }
        const float Mid = Settings.TierMidDistance;
        if (DistSq <= Mid * Mid) { return ENetLODTier::Mid; }
        return ENetLODTier::Far;
    }
}
