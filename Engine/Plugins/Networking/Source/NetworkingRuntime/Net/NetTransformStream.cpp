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
            case ENetLODTier::Near: return NetQuantize::PoseQuantum;
            case ENetLODTier::Mid:  return 0.01;
            default:                return 0.1;
            }
        }

        // Something far off only shows roughly where it faces.
        constexpr uint32 YawBitsOf(ENetLODTier Tier) { return Tier == ENetLODTier::Far ? 8 : 12; }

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

        namespace
        {
            // Small enough that a datagram is filled well, and large enough to spread what they share over many.
            constexpr int32 kPosesPerRun = 32;

            constexpr uint32 kCountBits = 5;
            static_assert(kPosesPerRun == 1 << kCountBits);

            // What the poses of a run have in common. Those of a crowd are written from one corner of it, in no more bits than the farthest needs.
            struct FRunShape
            {
                uint32 Count      = 0;
                uint32 Tier       = 0;
                bool   bLocals    = false; // some are relative to a parent
                bool   bScales    = false;
                bool   bTilted    = false; // some are not upright
                bool   bCharacters = false;
                bool   bPosed     = false; // some characters look up or down, crouch or jump
                uint32 GuidBits   = 0;     // of the gaps between ids
                uint32 GroundBits = 0;     // of X and Z
                uint32 HeightBits = 0;

                void Serialize(FNetArchive& Ar)
                {
                    uint32 Last = Ar.IsWriting() ? Count - 1 : 0;
                    Ar.SerializeBits(&Last, kCountBits);
                    Count = Last + 1;
                    Ar.SerializeBits(&Tier, 2);
                    Ar.SerializeBit(bLocals);
                    Ar.SerializeBit(bScales);
                    Ar.SerializeBit(bTilted);
                    Ar.SerializeBit(bCharacters);
                    Ar.SerializeBit(bPosed);
                    Ar.SerializeBits(&GuidBits, 5);
                    Ar.SerializeBits(&GroundBits, 6);
                    Ar.SerializeBits(&HeightBits, 6);
                }
            };

            uint32 BitsFor(int64 Largest) { return static_cast<uint32>(std::bit_width(static_cast<uint64>(Largest))); }

            // One that would leave the others no corner to be written from goes by itself as well.
            bool IsLocal(const FTransformSendRecord& Pose)
            {
                return Pose.bLocal || !std::isfinite(Pose.Pos.x) || !std::isfinite(Pose.Pos.y) || !std::isfinite(Pose.Pos.z);
            }

            bool IsPosed(const FTransformSendRecord& Pose) { return Pose.Pitch != 0 || Pose.MoveState != 0; }

            void WritePoseRun(FNetArchive& Writer, TSpan<const FTransformSendRecord> Poses, ENetLODTier Tier)
            {
                FRunShape Shape;
                Shape.Count = static_cast<uint32>(Poses.Num());
                Shape.Tier  = static_cast<uint32>(Tier);

                FVector3 Low(TNumericLimits<float>::Max());
                for (const FTransformSendRecord& Pose : Poses)
                {
                    if (IsLocal(Pose)) { Shape.bLocals = true; }
                    else               { Low = Math::Min(Low, Pose.Pos); }
                    Shape.bScales     |= Pose.bScale;
                    Shape.bCharacters |= Pose.bCharacter;
                    Shape.bPosed      |= Pose.bCharacter && IsPosed(Pose);
                    Shape.bTilted     |= Tier != ENetLODTier::Far && !IsYawOnly(Pose.Rot);
                }
                const FVector3 Floor = Low.x == TNumericLimits<float>::Max() ? FVector3(0.0f) : FVector3(std::floor(Low.x), std::floor(Low.y), std::floor(Low.z));
                const NetQuantize::FQuantizedVector Corner = NetQuantize::FQuantizedVector::FromVector(Floor, 1.0);

                const double Quantum = TierPosQuantum(Tier);
                TInlineVector<NetQuantize::FQuantizedVector, kPosesPerRun> Offsets;
                int64 Ground = 0, Height = 0;
                uint32 Gap = 0;
                for (int32 Index = 0; Index < Poses.Num(); ++Index)
                {
                    const FTransformSendRecord& Pose = Poses[Index];
                    const bool bLocal = IsLocal(Pose);
                    const NetQuantize::FQuantizedVector& Offset = Offsets.AddGetRef(NetQuantize::FQuantizedVector::FromVector(bLocal ? Pose.Pos : Pose.Pos - Floor, Quantum));
                    if (!bLocal)
                    {
                        Ground |= Offset.X | Offset.Z;
                        Height |= Offset.Y;
                    }
                    if (Index > 0) { Gap |= Pose.Guid - Poses[Index - 1].Guid - 1; }
                }
                Shape.GuidBits   = BitsFor(Gap);
                Shape.GroundBits = BitsFor(Ground);
                Shape.HeightBits = BitsFor(Height);

                Shape.Serialize(Writer);
                Net::WriteNetGuid(Writer, Poses[0].Guid);
                Corner.Write(Writer);
                for (int32 Index = 0; Index < Poses.Num(); ++Index)
                {
                    const FTransformSendRecord& Pose = Poses[Index];
                    NetQuantize::FQuantizedVector Offset = Offsets[Index];
                    if (Index > 0)
                    {
                        uint32 Between = Pose.Guid - Poses[Index - 1].Guid - 1;
                        Writer.SerializeBits(&Between, Shape.GuidBits);
                    }
                    bool bLocal = IsLocal(Pose);
                    if (Shape.bLocals) { Writer.SerializeBit(bLocal); }
                    if (bLocal)
                    {
                        Offset.Write(Writer);
                    }
                    else
                    {
                        Writer.SerializeBits(&Offset.X, Shape.GroundBits);
                        Writer.SerializeBits(&Offset.Z, Shape.GroundBits);
                        Writer.SerializeBits(&Offset.Y, Shape.HeightBits);
                    }

                    bool bTilted = !IsYawOnly(Pose.Rot);
                    if (Shape.bTilted) { Writer.SerializeBit(bTilted); }
                    if (Shape.bTilted && bTilted) { NetQuantize::FQuantizedQuat::FromQuat(Pose.Rot).Write(Writer); }
                    else                          { WriteYaw(Writer, Pose.Rot, YawBitsOf(Tier)); }

                    bool bScale = Pose.bScale;
                    if (Shape.bScales) { Writer.SerializeBit(bScale); }
                    if (bScale)
                    {
                        const NetQuantize::FQuantizedVector Scale = NetQuantize::FQuantizedVector::FromVector(Pose.Scale, NetQuantize::ScaleQuantum);
                        bool bPlain = Scale == NetQuantize::FQuantizedVector::FromVector(FVector3(1.0f), NetQuantize::ScaleQuantum);
                        Writer.SerializeBit(bPlain);
                        if (!bPlain) { Scale.Write(Writer); }
                    }

                    bool bCharacter = Pose.bCharacter;
                    if (Shape.bCharacters) { Writer.SerializeBit(bCharacter); }
                    bool bPosed = bCharacter && IsPosed(Pose);
                    if (Shape.bPosed && bCharacter) { Writer.SerializeBit(bPosed); }
                    if (bPosed)
                    {
                        int8  Pitch     = Pose.Pitch;
                        uint8 MoveState = Pose.MoveState;
                        bool  bStanding = MoveState == 0;
                        Writer.SerializeBits(&Pitch, 8);
                        Writer.SerializeBit(bStanding);
                        if (!bStanding) { Writer.SerializeBits(&MoveState, 8); }
                    }
                }
                Writer.AlignToByte();
            }

            bool ReadPoseRun(FNetArchive& Reader, TFunctionRef<void(uint32, FNetReceivedPose&)> Take)
            {
                FRunShape Shape;
                Shape.Serialize(Reader);
                uint32 Guid = Net::ReadNetGuid(Reader);
                NetQuantize::FQuantizedVector Corner;
                Corner.Read(Reader);
                const FVector3    Floor   = Corner.ToVector(1.0);
                const ENetLODTier Tier    = static_cast<ENetLODTier>(Shape.Tier);
                const double      Quantum = TierPosQuantum(Tier);
                for (uint32 Index = 0; Index < Shape.Count; ++Index)
                {
                    if (Index > 0)
                    {
                        uint32 Between = 0;
                        Reader.SerializeBits(&Between, Shape.GuidBits);
                        Guid += Between + 1;
                    }
                    FNetReceivedPose Pose;
                    bool bLocal = false;
                    if (Shape.bLocals) { Reader.SerializeBit(bLocal); }
                    NetQuantize::FQuantizedVector Offset;
                    if (bLocal)
                    {
                        Offset.Read(Reader);
                    }
                    else
                    {
                        Reader.SerializeBits(&Offset.X, Shape.GroundBits);
                        Reader.SerializeBits(&Offset.Z, Shape.GroundBits);
                        Reader.SerializeBits(&Offset.Y, Shape.HeightBits);
                    }
                    Pose.Sample.Pos = Offset.ToVector(Quantum) + (bLocal ? FVector3(0.0f) : Floor);

                    bool bTilted = false;
                    if (Shape.bTilted) { Reader.SerializeBit(bTilted); }
                    if (bTilted)
                    {
                        NetQuantize::FQuantizedQuat Rot;
                        Rot.Read(Reader);
                        Pose.Sample.Rot = Rot.ToQuat();
                    }
                    else
                    {
                        Pose.Sample.Rot = ReadYaw(Reader, YawBitsOf(Tier));
                    }

                    bool bScale = false;
                    if (Shape.bScales) { Reader.SerializeBit(bScale); }
                    if (bScale)
                    {
                        bool bPlain = false;
                        Reader.SerializeBit(bPlain);
                        NetQuantize::FQuantizedVector Scale;
                        if (!bPlain) { Scale.Read(Reader); }
                        Pose.Scale = bPlain ? FVector3(1.0f) : Scale.ToVector(NetQuantize::ScaleQuantum);
                    }

                    bool bCharacter = false;
                    if (Shape.bCharacters) { Reader.SerializeBit(bCharacter); }
                    if (bCharacter)
                    {
                        int8 Pitch  = 0;
                        bool bPosed = false;
                        if (Shape.bPosed) { Reader.SerializeBit(bPosed); }
                        if (bPosed)
                        {
                            bool bStanding = false;
                            Reader.SerializeBits(&Pitch, 8);
                            Reader.SerializeBit(bStanding);
                            if (!bStanding) { Reader.SerializeBits(&Pose.Sample.MoveState, 8); }
                        }
                        Pose.Pitch = Pitch;
                    }
                    if (Reader.HasError())
                    {
                        return false;
                    }
                    Take(Guid, Pose);
                }
                Reader.AlignToByte();
                return true;
            }
        }

        void WritePoseRuns(TSpan<const FTransformSendRecord> Poses, ENetLODTier Tier, TVector<uint8>& OutBytes, TVector<FNetPoseRun>& OutRuns)
        {
            FNetArchive Writer(OutBytes);
            for (int32 First = 0; First < Poses.Num(); )
            {
                // Ids handed out at runtime are far from the map's, so the gap between the two is in no run.
                const bool bDynamic = Poses[First].Guid >= NetGUID_DynamicStart;
                int32 Last = First;
                while (Last < Poses.Num() && Last - First < kPosesPerRun && (Poses[Last].Guid >= NetGUID_DynamicStart) == bDynamic) { ++Last; }
                WritePoseRun(Writer, Poses.Mid(First, Last - First), Tier);
                OutRuns.Emplace(OutBytes.Num(), Last - First);
                First = Last;
            }
        }

        bool ReadPoseRuns(FNetArchive& Reader, TFunctionRef<void(uint32 Guid, FNetReceivedPose& Pose)> Take)
        {
            while (!Reader.HasError() && Reader.Tell() < Reader.TotalSize())
            {
                if (!ReadPoseRun(Reader, Take)) { return false; }
            }
            return !Reader.HasError();
        }

        void WritePoseBlock(const FNetRecords& Records, uint32 RestTick, TVector<FTransformSendRecord>& Scratch, FNetPoseBlock& Block)
        {
            const auto IsNew   = [&](uint32 At) { return At > Block.Key.Since; };
            const auto IsAgain = [&](uint32 At) { return At > Block.Key.RestSince && At <= RestTick; };
            Scratch.Reset();
            for (const FNetGroup::FMember& Member : Records.Groups[Block.Key.Group].Members)
            {
                const FNetRecord& Record = Records[Member.Record];
                const bool bScale = IsNew(Record.Seq.Scale) || IsAgain(Record.Seq.Scale);
                // One still on its way is told where it is soon enough without hearing its last pose again.
                const bool bPose  = IsNew(Record.Seq.Pose) || (!Record.bPoseHeld && IsAgain(Record.Seq.Pose));
                if ((Record.Flags & NETREC_Movement) && (bScale || bPose))
                {
                    FTransformSendRecord& Pose = Scratch.EmplaceGetRef();
                    Pose.Guid       = Member.Guid;
                    Pose.Pos        = Record.Pos;
                    Pose.bLocal     = (Record.Flags & NETREC_Local) != 0;
                    Pose.Rot        = Record.Rot.ToQuat();
                    Pose.bScale     = bScale;
                    Pose.Scale      = Record.Scale.ToVector(NetQuantize::ScaleQuantum);
                    Pose.bCharacter = (Record.Flags & NETREC_Character) != 0;
                    Pose.Pitch      = Record.Pitch;
                    Pose.MoveState  = Record.MoveState;
                }
            }
            WritePoseRuns(Scratch, Block.Key.Tier, Block.Bytes, Block.Runs);
        }

        namespace
        {
            constexpr int32 kFrameBytes = sizeof(uint16);

            // Of a snapshot before its first run, with the count of its poses last.
            constexpr int32 kSnapshotHeaderBytes = kFrameBytes + sizeof(uint8) + sizeof(uint32) + sizeof(double) + sizeof(uint16);

            void PatchUInt16(TVector<uint8>& Bytes, int32 At, int32 Value)
            {
                const uint16 Written = static_cast<uint16>(Value);
                Memory::Memcpy(Bytes.GetData() + At, &Written, sizeof(Written));
            }
        }

        void FNetSnapshotWriter::Begin()
        {
            Start = Outbox.Movement.Num();
            Count = 0;
            uint16 Unknown = 0;
            uint8  Type    = static_cast<uint8>(ENetMessage::TransformSnapshot);
            uint32 Seq     = NetProperties::BeginPacket(Delivery, Now).Seq;
            double Time    = ServerTime;
            FNetArchive Writer(Outbox.Movement);
            Writer << Unknown << Type << Seq << Time << Unknown;
        }

        void FNetSnapshotWriter::Add(const FNetPoseBlock& Block, const FNetSentPoses& Told)
        {
            int32 From = 0;
            for (const FNetPoseRun& Run : Block.Runs)
            {
                const int32 Size = Run.End - From;
                if (Start >= 0 && Outbox.Movement.Num() - Start + Size > NetProperties::kPacketBudgetBytes) { Finish(); }
                if (Start < 0) { Begin(); }

                TVector<FNetSentPoses>& InPacket = Delivery.InFlight.Last().Poses;
                if (InPacket.IsEmpty() || InPacket.Last().Group != Told.Group) { InPacket.Add(Told); }
                Outbox.Movement.Append(Block.Bytes.GetData() + From, Size);
                Outbox.PosesSent += static_cast<uint32>(Run.Count);
                Count += static_cast<uint16>(Run.Count);
                From = Run.End;
            }
        }

        void FNetSnapshotWriter::AddNothing()
        {
            if (Start < 0) { Begin(); }
        }

        void FNetSnapshotWriter::Finish()
        {
            if (Start >= 0)
            {
                PatchUInt16(Outbox.Movement, Start, Outbox.Movement.Num() - Start - kFrameBytes);
                PatchUInt16(Outbox.Movement, Start + kSnapshotHeaderBytes - static_cast<int32>(sizeof(uint16)), Count);
                Outbox.MovementEnds.Add(Outbox.Movement.Num());
                Start = -1;
            }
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
                R.Pos    = T.GetLocation();
                R.Rot    = T.GetRotation();
                R.bScale = bScale;
                R.Scale  = T.GetScale();
                Records.Add(R);
            });

            Algo::Sort(Records, [](const FTransformSendRecord& A, const FTransformSendRecord& B) { return A.Guid < B.Guid; });

            TVector<uint8>       Bytes;
            TVector<FNetPoseRun> Runs;
            WritePoseRuns(Records, ENetLODTier::Near, Bytes, Runs);
            TVector<uint8> Message;
            const auto Close = [&]
            {
                if (!Message.IsEmpty()) { Net::AppendFramedMessage(OutBatch, Message.GetData(), static_cast<SIZE_T>(Message.Num())); }
                Message.Reset();
            };
            int32 From = 0;
            for (const FNetPoseRun& Run : Runs)
            {
                if (Message.Num() + Run.End - From + kFrameBytes > NetProperties::kPacketBudgetBytes) { Close(); }
                if (Message.IsEmpty()) { Message.Add(static_cast<uint8>(ENetMessage::ClientTransform)); }
                Message.Append(Bytes.GetData() + From, Run.End - From);
                From = Run.End;
            }
            Close();
        }

        void SendOwnedTransforms(ECS::FRegistry& Registry, FNetWorldState& State, float DeltaTime)
        {
            TVector<uint8> Batch;
            WriteOwnedTransforms(Registry, DeltaTime, Batch);
            // A datagram each, so a lost one costs only what was in it.
            Net::ForEachFramedMessage(Batch.GetData(), static_cast<SIZE_T>(Batch.Num()), [&State](const uint8* Msg, SIZE_T Size)
            {
                State.Transport->Send(State.ServerConnection, Msg - kFrameBytes, Size + kFrameBytes, 0, ESendMode::UnreliableSequenced);
            });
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

        namespace
        {
            // Client, a pose the host sent.
            void TakeHostPose(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Guid, const FNetReceivedPose& Pose)
            {
                // The host counts this one as delivered, so it is kept until the entity can use it.
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
                if (TakesPoses(Registry, Entity)) { TakePose(Registry, Entity, Pose); }
                else                              { State.HeldPoses.FindOrAdd(Guid) = Pose; }
            }

            // Host, a pose a client sent, taken only for what that client owns. Characters are simulated here and not by their owner.
            void TakeClientPose(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Sender, uint32 Guid, FNetReceivedPose& Pose)
            {
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
                const SNetworkComponent* Net = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
                if (Net != nullptr && Net->OwningConnectionId == Sender && StreamsMovement(Registry, Entity, *Net)
                    && !NetPrediction::IsPredictedCharacter(Registry, Entity) && Registry.HasAll<STransformComponent>(Entity))
                {
                    Pose.Pitch.Reset();
                    TakePose(Registry, Entity, Pose);
                }
            }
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

            State.LatestServerTime = Math::Max(SampleTime, State.LatestServerTime);
            ReadPoseRuns(Reader, [&](uint32 Guid, FNetReceivedPose& Pose)
            {
                Pose.Sample.Time = SampleTime;
                Pose.Seq         = Seq;
                TakeHostPose(Registry, State, Guid, Pose);
            });
        }

        // Server, buffer each client-owned pose into its ring (gated on ownership). Relayed raw next snapshot.
        void ApplyClientTransform(ECS::FRegistry& Registry, FNetWorldState& State, uint32 SenderConn, double ServerNow, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8 Type = 0;
            Reader << Type;
            State.LatestServerTime = Math::Max(ServerNow, State.LatestServerTime);
            ReadPoseRuns(Reader, [&](uint32 Guid, FNetReceivedPose& Pose)
            {
                Pose.Sample.Time = ServerNow;
                TakeClientPose(Registry, State, SenderConn, Guid, Pose);
            });
        }
    }
}
