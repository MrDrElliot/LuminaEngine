#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetReplicationGraph.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Scripting/ScriptNet.h"
#include "TaskSystem/TaskSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Net/NetInterpolation.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        double TierPosQuantum(ENetLODTier Tier)
        {
            switch (Tier)
            {
            case ENetLODTier::Near: return 0.001;
            case ENetLODTier::Mid:  return 0.01;
            default:                return 0.1;
            }
        }

        constexpr uint32 YawBits    = 12;

        constexpr uint32 FarYawBits = 8;

        // An upright pose turns about Y alone, which covers characters and most props on the ground.
        bool IsYawOnly(const FQuat& Rot)
        {
            return Math::Abs(Rot.x) < 1.0e-3f && Math::Abs(Rot.z) < 1.0e-3f;
        }

        void WriteYaw(FNetArchive& Writer, const FQuat& Rot, uint32 Bits)
        {
            float Norm = Math::YawFirstEulerAngles(Rot).y / Math::TwoPi<float>() + 0.5f;
            Norm -= std::floor(Norm);
            uint32 Packed = static_cast<uint32>(Norm * static_cast<float>(1u << Bits) + 0.5f) & ((1u << Bits) - 1u);
            Writer.SerializeBits(&Packed, Bits);
        }

        FQuat ReadYaw(FNetArchive& Reader, uint32 Bits)
        {
            uint32 Packed = 0;
            Reader.SerializeBits(&Packed, Bits);
            const float Yaw = (static_cast<float>(Packed) / static_cast<float>(1u << Bits) - 0.5f) * Math::TwoPi<float>();
            return FQuat(FVector3(0.0f, Yaw, 0.0f));
        }

        void WriteTransformRecord(FNetArchive& Writer, const FTransformSendRecord& R, const FVector3& Anchor)
        {
            uint8 Tier = static_cast<uint8>(R.Tier);
            Writer.SerializeBits(&Tier, 2);
            Net::WriteNetGuid(Writer, R.Guid);

            // Relative to the receiver's own position the numbers stay small, but an attached child's local pose does not.
            const double Quantum = TierPosQuantum(R.Tier);
            const NetQuantize::FQuantizedVector Relative = NetQuantize::FQuantizedVector::FromVector(R.Pos - Anchor, Quantum);
            const NetQuantize::FQuantizedVector Absolute = NetQuantize::FQuantizedVector::FromVector(R.Pos, Quantum);
            auto Magnitude = [](const NetQuantize::FQuantizedVector& V) { return std::llabs(V.X) + std::llabs(V.Y) + std::llabs(V.Z); };
            bool bAnchored = Magnitude(Relative) < Magnitude(Absolute);
            Writer.SerializeBit(bAnchored);
            (bAnchored ? Relative : Absolute).Write(Writer);

            if (R.Tier == ENetLODTier::Far)
            {
                // Far entities need no full orientation fidelity, so only the heading rides.
                WriteYaw(Writer, R.Rot, FarYawBits);
            }
            else
            {
                bool bYawOnly = IsYawOnly(R.Rot);
                Writer.SerializeBit(bYawOnly);
                if (bYawOnly)
                {
                    WriteYaw(Writer, R.Rot, YawBits);
                }
                else
                {
                    NetQuantize::FQuantizedQuat::FromQuat(R.Rot).Write(Writer);
                }
            }

            bool bScale = R.bScale;
            Writer.SerializeBit(bScale); // 1-bit has-scale flag
            if (bScale)
            {
                NetQuantize::FQuantizedVector::FromVector(R.Scale, NetQuantize::ScaleQuantum).Write(Writer);
            }

            bool bCharacter = R.bCharacter;
            Writer.SerializeBit(bCharacter);
            if (bCharacter)
            {
                uint8 Packed = static_cast<uint8>(R.Pitch);
                Writer.SerializeBits(&Packed, 8);
                uint8 MoveState = R.MoveState;
                Writer.SerializeBits(&MoveState, 8);
            }
        }

        // Frames Records as messages of at most RecordsPerFrame, each led by WriteHeader, and returns the largest message size.
        uint32 AppendTransformFrames(TVector<uint8>& Batch, TVector<uint8>& Scratch, const TVector<FTransformSendRecord>& Records, const FVector3& Anchor,
                                     int32 RecordsPerFrame, TFunctionRef<void(FNetArchive&, uint16)> WriteHeader)
        {
            uint32 LargestFrame = 0;
            for (int32 Begin = 0; Begin < Records.Num(); Begin += RecordsPerFrame)
            {
                const int32 End = Math::Min(Records.Num(), Begin + RecordsPerFrame);
                Scratch.Reset();
                FNetArchive Writer(Scratch);
                WriteHeader(Writer, static_cast<uint16>(End - Begin));
                for (int32 i = Begin; i < End; ++i) { WriteTransformRecord(Writer, Records[i], Anchor); }
                LargestFrame = Math::Max(LargestFrame, static_cast<uint32>(Scratch.Num()));
                Net::AppendFramedMessage(Batch, Scratch.GetData(), static_cast<SIZE_T>(Scratch.Num()));
            }
            return LargestFrame;
        }

        // Returns true to send, and bOutScale says whether scale must ride along on the wire.
        bool PrepareTransformSend(SNetworkComponent& Net, FRepTransform& Rep, const FVector3& Pos, const FQuat& Rot, const FVector3& Scale, float DeltaTime, bool bForceResend, bool& bOutScale)
        {
            Rep.TimeSinceLastSend += DeltaTime;

            const NetQuantize::FQuantizedVector QPos   = NetQuantize::FQuantizedVector::FromVector(Pos);
            const NetQuantize::FQuantizedQuat   QRot   = NetQuantize::FQuantizedQuat::FromQuat(Rot);
            const NetQuantize::FQuantizedVector QScale = NetQuantize::FQuantizedVector::FromVector(Scale, NetQuantize::ScaleQuantum);

            const bool bPoseChanged  = !Rep.bSendCacheValid || QPos != Rep.LastSentPos || QRot != Rep.LastSentRot;
            const bool bScaleChanged = !Rep.bSendCacheValid || QScale != Rep.LastSentScale;

            bOutScale = false;
            if (!bForceResend)
            {
                if (Rep.bSendCacheValid && !bPoseChanged && !bScaleChanged)
                {
                    return false; // unchanged since last send
                }
                const float Interval = (Net.NetUpdateFrequency > 0.0f) ? (1.0f / Net.NetUpdateFrequency) : 0.0f;
                if (Rep.TimeSinceLastSend < Interval)
                {
                    return false; // throttled
                }
            }

            // Send scale only when it actually changed, or on a baseline/keyframe (first send included).
            bOutScale = bScaleChanged || bForceResend || !Rep.bSendCacheValid;

            Rep.LastSentPos       = QPos;
            Rep.LastSentRot       = QRot;
            Rep.LastSentScale     = QScale;
            Rep.bSendCacheValid   = true;
            Rep.TimeSinceLastSend = 0.0f;
            return true;
        }

        // Runs on the exclusive network system, so structural changes are safe here.
        void EnsureRepTransforms(ECS::FRegistry& Registry)
        {
            LUMINA_PROFILE_SCOPE();
            Registry.View<ECS::Read<SNetworkComponent>>().ForEach([&](ECS::FEntity Entity, const SNetworkComponent& Net)
            {
                const bool bQualifies = Net.bReplicates && StreamsMovement(Registry, Entity, Net) && Net.bNetLoadOnClient
                    && Registry.HasAll<STransformComponent>(Entity);
                const bool bHas = Registry.HasAll<FRepTransform>(Entity);

                // An entity this peer now moves would otherwise be pulled back to where another peer last had it.
                const bool bMovedByHost = Net.LocalRole == ENetRole::Authority
                    && (Net.OwningConnectionId == 0 || NetPrediction::IsPredictedCharacter(Registry, Entity));
                if ((!bQualifies || bMovedByHost || Net.LocalRole == ENetRole::AutonomousProxy) && Registry.HasAll<FNetInterpolation>(Entity))
                {
                    Registry.Remove<FNetInterpolation>(Entity);
                }

                if (bQualifies && !bHas)
                {
                    Registry.Emplace<FRepTransform>(Entity).NetGUID = Net.NetGUID.Value;
                }
                else if (!bQualifies && bHas)
                {
                    Registry.Remove<FRepTransform>(Entity);
                }
                else if (bQualifies)
                {
                    Registry.Get<ECS::Write<FRepTransform>>(Entity).NetGUID = Net.NetGUID.Value;
                }
            });
        }

        // Client -> server. Frames the pose of entities this client owns (AutonomousProxy) for the upstream send.
        void WriteOwnedTransforms(ECS::FRegistry& Registry, float DeltaTime, TVector<uint8>& OutBatch)
        {
            auto TransformStorage = Registry.GetStorage<STransformComponent>();

            TVector<FTransformSendRecord> Records;
            Registry.View<ECS::Write<SNetworkComponent>, ECS::Write<FRepTransform>>().ForEach([&](ECS::FEntity Entity, ECS::TMut<SNetworkComponent> NetMut, ECS::TMut<FRepTransform> RepMut)
            {
                if (NetMut.Get().LocalRole != ENetRole::AutonomousProxy || !NetMut.Get().bReplicatesMovement
                    || NetPrediction::IsPredictedCharacter(Registry, Entity) || !TransformStorage.Contains(Entity))
                {
                    return;
                }
                FRepTransform& Rep = RepMut.GetMut();
                SNetworkComponent& Net = NetMut.GetMut();
                const STransformComponent& T = TransformStorage.Read(Entity);

                bool bScale = false;
                if (!PrepareTransformSend(Net, Rep, T.GetLocation(), T.GetRotation(), T.GetScale(), DeltaTime, false, bScale))
                {
                    return;
                }
                FTransformSendRecord R;
                R.Guid   = Net.NetGUID.Value;
                R.Tier   = ENetLODTier::Near; // the owner's own pawn -> full precision upstream
                R.Pos    = T.GetLocation();
                R.Rot    = T.GetRotation();
                R.bScale = bScale;
                R.Scale  = T.GetScale();
                Records.Add(R);
            });

            TVector<uint8> Scratch;
            AppendTransformFrames(OutBatch, Scratch, Records, FVector3(0.0f), MaxRecordsPerFrame, [](FNetArchive& Writer, uint16 Count)
            {
                uint8 Type = static_cast<uint8>(ENetMessage::ClientTransform);
                Writer << Type;
                Writer << Count;
            });
        }

        void SendOwnedTransforms(ECS::FRegistry& Registry, FNetWorldState& State, float DeltaTime)
        {
            TVector<uint8> Batch;
            WriteOwnedTransforms(Registry, DeltaTime, Batch);
            if (!Batch.IsEmpty())
            {
                State.Transport->Send(State.ServerConnection, Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), 0, ESendMode::UnreliableSequenced);
            }
        }

        // Returns false on a decode error so the caller breaks the batch.
        bool ReadTransformIntoRing(ECS::FRegistry& Registry, FNetWorldState& State, FNetArchive& Reader, double SampleTime, bool bSkipAutonomous,
                                   uint32 OwnerGate, const FVector3& Anchor)
        {
            // Decode mirrors WriteTransformRecord, where the tier byte selects quantum and precision.
            uint8 TierByte = 0;
            Reader.SerializeBits(&TierByte, 2);
            const ENetLODTier Tier = static_cast<ENetLODTier>(TierByte);
            const uint32 Guid = Net::ReadNetGuid(Reader);

            bool bAnchored = false;
            Reader.SerializeBit(bAnchored);
            NetQuantize::FQuantizedVector QPos;
            QPos.Read(Reader);
            const FVector3 Pos = QPos.ToVector(TierPosQuantum(Tier)) + (bAnchored ? Anchor : FVector3(0.0f));

            FQuat Rot;
            if (Tier == ENetLODTier::Far)
            {
                Rot = ReadYaw(Reader, FarYawBits);
            }
            else
            {
                bool bYawOnly = false;
                Reader.SerializeBit(bYawOnly);
                if (bYawOnly)
                {
                    Rot = ReadYaw(Reader, YawBits);
                }
                else
                {
                    NetQuantize::FQuantizedQuat QRot;
                    QRot.Read(Reader);
                    Rot = QRot.ToQuat();
                }
            }

            bool bScale = false;
            Reader.SerializeBit(bScale);
            NetQuantize::FQuantizedVector QScale;
            if (bScale)
            {
                QScale.Read(Reader);
            }
            bool bCharacter = false;
            Reader.SerializeBit(bCharacter);
            uint8 PackedPitch = 0;
            uint8 MoveState = 0;
            if (bCharacter)
            {
                Reader.SerializeBits(&PackedPitch, 8);
                Reader.SerializeBits(&MoveState, 8);
            }
            if (Reader.HasError())
            {
                return false;
            }

            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            if (Entity == ECS::NullEntity || !Registry.IsValid(Entity) || !Registry.HasAll<STransformComponent>(Entity))
            {
                return true; // unknown/late entity; skip but keep parsing the batch
            }

            const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity);
            // A pose sent before the sender saw the attachment would otherwise recreate the ring it just dropped.
            if (Net != nullptr && !StreamsMovement(Registry, Entity, *Net))
            {
                return true;
            }
            // The client skips entities it controls, since the server pose would be stale.
            if (bSkipAutonomous && Net != nullptr && Net->LocalRole == ENetRole::AutonomousProxy)
            {
                return true;
            }
            // The server only accepts poses for entities the sender actually owns, and simulates its characters itself.
            if (OwnerGate != 0 && (Net == nullptr || Net->OwningConnectionId != OwnerGate || NetPrediction::IsPredictedCharacter(Registry, Entity)))
            {
                return true;
            }

            // Only another player's character takes the pitch, since the owner's own view is its input.
            if (bCharacter && OwnerGate == 0)
            {
                if (SCharacterControllerComponent* Controller = Registry.TryGet<ECS::Write<SCharacterControllerComponent>>(Entity))
                {
                    Controller->LookInput.y = ViewPitchDegrees(static_cast<int8>(PackedPitch));
                }
            }

            FNetInterpolation& Remote = Registry.GetOrEmplace<FNetInterpolation>(Entity);
            Remote.Ring.Push(SampleTime, Pos, Rot, MoveState);
            if (bScale)
            {
                Remote.Scale = QScale.ToVector(NetQuantize::ScaleQuantum);
            }
            return true;
        }

        // Client, buffer each received pose into the entity's ring; the interp system writes the smoothed pose.
        void ApplyTransformSnapshot(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            LUMINA_PROFILE_SCOPE();
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type; // ENetMessage::TransformSnapshot (already routed by the caller)
            double SampleTime = 0.0;
            Reader << SampleTime;
            uint16 Count = 0;
            Reader << Count;
            NetQuantize::FQuantizedVector QAnchor;
            QAnchor.Read(Reader);
            const FVector3 Anchor = QAnchor.ToVector(SnapshotAnchorQuantum);

            State.LatestServerTime = Math::Max(SampleTime, State.LatestServerTime);

            for (uint16 Index = 0; Index < Count; ++Index)
            {
                if (!ReadTransformIntoRing(Registry, State, Reader, SampleTime, /*bSkipAutonomous*/ true, /*OwnerGate*/ 0, Anchor))
                {
                    break;
                }
            }
        }

        // Server, buffer each client-owned pose into its ring (gated on ownership). Relayed raw next snapshot.
        void ApplyClientTransform(ECS::FRegistry& Registry, FNetWorldState& State, uint32 SenderConn, double ServerNow, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8  Type  = 0;
            uint16 Count = 0;
            Reader << Type;
            Reader << Count;

            State.LatestServerTime = Math::Max(ServerNow, State.LatestServerTime);

            for (uint16 i = 0; i < Count; ++i)
            {
                if (!ReadTransformIntoRing(Registry, State, Reader, ServerNow, /*bSkipAutonomous*/ false, /*OwnerGate*/ SenderConn, FVector3(0.0f)))
                {
                    break;
                }
            }
        }
    }
}
