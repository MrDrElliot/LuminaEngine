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

        uint32 AppendTransformFrame(TVector<uint8>& Batch, TVector<uint8>& Scratch, const TVector<FTransformSendRecord>& Records, int32 Begin, int32 End,
                                    const FVector3& Anchor, TFunctionRef<void(FNetArchive&, uint16)> WriteHeader)
        {
            Scratch.Reset();
            FNetArchive Writer(Scratch);
            WriteHeader(Writer, static_cast<uint16>(End - Begin));
            for (int32 i = Begin; i < End; ++i) { WriteTransformRecord(Writer, Records[i], Anchor); }
            Net::AppendFramedMessage(Batch, Scratch.GetData(), static_cast<SIZE_T>(Scratch.Num()));
            return static_cast<uint32>(Scratch.Num());
        }

        uint32 AppendTransformFrames(TVector<uint8>& Batch, TVector<uint8>& Scratch, const TVector<FTransformSendRecord>& Records, const FVector3& Anchor,
                                     int32 RecordsPerFrame, TFunctionRef<void(FNetArchive&, uint16)> WriteHeader)
        {
            uint32 LargestFrame = 0;
            for (int32 Begin = 0; Begin < Records.Num(); Begin += RecordsPerFrame)
            {
                const int32 End = Math::Min(Records.Num(), Begin + RecordsPerFrame);
                LargestFrame = Math::Max(LargestFrame, AppendTransformFrame(Batch, Scratch, Records, Begin, End, Anchor, WriteHeader));
            }
            return LargestFrame;
        }

        // Returns true to send, and bOutScale says whether scale must ride along on the wire.
        bool PrepareTransformSend(const SNetworkComponent& Net, FNetUploadedPose& Rep, const FVector3& Pos, const FQuat& Rot, const FVector3& Scale, float DeltaTime, bool& bOutScale)
        {
            constexpr uint8 kRestRepeats       = 3;
            constexpr float kRestRepeatSeconds = 0.1f;

            Rep.TimeSinceLastSend += DeltaTime;

            const NetQuantize::FQuantizedVector QPos   = NetQuantize::FQuantizedVector::FromVector(Pos);
            const NetQuantize::FQuantizedQuat   QRot   = NetQuantize::FQuantizedQuat::FromQuat(Rot);
            const NetQuantize::FQuantizedVector QScale = NetQuantize::FQuantizedVector::FromVector(Scale, NetQuantize::ScaleQuantum);

            const bool bPoseChanged  = !Rep.bSendCacheValid || QPos != Rep.LastSentPos || QRot != Rep.LastSentRot;
            const bool bScaleChanged = !Rep.bSendCacheValid || QScale != Rep.LastSentScale;
            const bool bChanged      = bPoseChanged || bScaleChanged;

            const float Interval = bChanged ? (Net.NetUpdateFrequency > 0.0f ? 1.0f / Net.NetUpdateFrequency : 0.0f) : kRestRepeatSeconds;
            if ((!bChanged && Rep.RestRepeats == kRestRepeats) || Rep.TimeSinceLastSend < Interval)
            {
                return false;
            }

            bOutScale             = true;
            Rep.RestRepeats       = bChanged ? 0 : Rep.RestRepeats + 1;
            Rep.LastSentPos       = QPos;
            Rep.LastSentRot       = QRot;
            Rep.LastSentScale     = QScale;
            Rep.bSendCacheValid   = true;
            Rep.TimeSinceLastSend = 0.0f;
            return true;
        }

        void DropFollowedPoses(ECS::FRegistry& Registry)
        {
            TVector<ECS::FEntity> Dropped;
            for (auto [Entity, Remote, Net] : Registry.View<ECS::Read<FNetInterpolation>, ECS::Read<SNetworkComponent>>().Each())
            {
                const bool bFollows    = Net.bReplicates && Net.bNetLoadOnClient && StreamsMovement(Registry, Entity, Net) && Registry.HasAll<STransformComponent>(Entity);
                const bool bMovedByHost = Net.LocalRole == ENetRole::Authority
                    && (Net.OwningConnectionId == 0 || NetPrediction::IsPredictedCharacter(Registry, Entity));
                if (!bFollows || bMovedByHost || Net.LocalRole == ENetRole::AutonomousProxy)
                {
                    Dropped.Add(Entity);
                }
            }
            for (const ECS::FEntity Entity : Dropped)
            {
                Registry.Remove<FNetInterpolation>(Entity);
            }
        }

        // Client -> server. Frames the pose of entities this client owns (AutonomousProxy) for the upstream send.
        void WriteOwnedTransforms(ECS::FRegistry& Registry, float DeltaTime, TVector<uint8>& OutBatch)
        {
            auto TransformStorage = Registry.GetStorage<STransformComponent>();

            TVector<FTransformSendRecord> Records;
            Registry.View<ECS::Read<SNetworkComponent>, ECS::Write<FNetUploadedPose>>().ForEach([&](ECS::FEntity Entity, const SNetworkComponent& Net, ECS::TMut<FNetUploadedPose> Uploaded)
            {
                if (NetPrediction::IsPredictedCharacter(Registry, Entity) || !TransformStorage.Contains(Entity))
                {
                    return;
                }
                const STransformComponent& T = TransformStorage.Read(Entity);

                bool bScale = false;
                if (!PrepareTransformSend(Net, Uploaded.GetMut(), T.GetLocation(), T.GetRotation(), T.GetScale(), DeltaTime, bScale))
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

        void TakePose(ECS::FRegistry& Registry, ECS::FEntity Entity, const FNetReceivedPose& Pose)
        {
            if (Pose.Pitch.IsSet())
            {
                if (SCharacterControllerComponent* Controller = Registry.TryGet<ECS::Write<SCharacterControllerComponent>>(Entity))
                {
                    Controller->LookInput.y = ViewPitchDegrees(*Pose.Pitch);
                }
            }

            FNetInterpolation& Remote = Registry.GetOrEmplace<FNetInterpolation>(Entity);
            Remote.Ring.Push(Pose.Sample);
            if (Pose.Scale.IsSet())
            {
                Remote.Scale = Pose.Scale;
            }
        }

        // An attached entity rides what it hangs from, and one this client moves itself has no use for the host's older pose.
        bool TakesPoses(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
            return Net != nullptr && StreamsMovement(Registry, Entity, *Net) && Net->LocalRole != ENetRole::AutonomousProxy && Registry.HasAll<STransformComponent>(Entity);
        }

        void ReleaseHeldPoses(ECS::FRegistry& Registry, FNetWorldState& State)
        {
            State.HeldPoses.RemoveAll([&](const auto& Held)
            {
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Held.Key });
                if (Entity == ECS::NullEntity)
                {
                    return Held.Value.Seq < State.PropertyAcks.Floor;
                }
                if (!TakesPoses(Registry, Entity))
                {
                    return false;
                }
                TakePose(Registry, Entity, Held.Value);
                return true;
            });
        }

        // Returns false on a decode error so the caller breaks the batch. A client's own upload names it as the OwnerGate, zero is the host's stream.
        bool ReadTransformIntoRing(ECS::FRegistry& Registry, FNetWorldState& State, FNetArchive& Reader, double SampleTime, uint32 OwnerGate,
                                   const FVector3& Anchor, uint32 Seq)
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

            FNetReceivedPose Pose{ { SampleTime, Pos, Rot, MoveState } };
            Pose.Seq = Seq;
            if (bScale)
            {
                Pose.Scale = QScale.ToVector(NetQuantize::ScaleQuantum);
            }

            const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
            if (OwnerGate == 0)
            {
                // Only another player's character takes the pitch, since the owner's own view is its input.
                if (bCharacter)
                {
                    Pose.Pitch = static_cast<int8>(PackedPitch);
                }
                // The host counts this one as delivered, so it is kept until the entity can use it.
                if (!TakesPoses(Registry, Entity))
                {
                    State.HeldPoses.FindOrAdd(Guid) = Pose;
                    return true;
                }
                TakePose(Registry, Entity, Pose);
                return true;
            }

            // The server only accepts poses for entities the sender actually owns, and simulates its characters itself.
            const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
            if (Net != nullptr && Net->OwningConnectionId == OwnerGate && StreamsMovement(Registry, Entity, *Net)
                && !NetPrediction::IsPredictedCharacter(Registry, Entity) && Registry.HasAll<STransformComponent>(Entity))
            {
                TakePose(Registry, Entity, Pose);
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
            uint32 Seq = 0;
            Reader << Seq;
            if (Reader.HasError() || Seq < State.PropertyAcks.Floor)
            {
                return; // sent before a spawn this client already holds, so it could undo it
            }
            NetProperties::NoteReceived(State.PropertyAcks, Seq);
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
                if (!ReadTransformIntoRing(Registry, State, Reader, SampleTime, /*OwnerGate*/ 0, Anchor, Seq))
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
                if (!ReadTransformIntoRing(Registry, State, Reader, ServerNow, SenderConn, FVector3(0.0f), 0))
                {
                    break;
                }
            }
        }
    }
}
