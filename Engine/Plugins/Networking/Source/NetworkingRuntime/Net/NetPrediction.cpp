#include "RuntimePCH.h"
#include "NetPrediction.h"
#include "NetWorldState.h"
#include "NetReplication.h"
#include "Components/NetworkComponent.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "World/World.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "Net/INetworkTransport.h"
#include "Log/Log.h"
#include "Config/NetworkSettings.h"

namespace Lumina::NetPrediction
{
    namespace
    {
        // How much of the time a client was silent its late moves may still make up for.
        constexpr float MaxBudgetSeconds = 0.25f;

        // Two machines never count time quite alike, and a client a hair faster is not cheating.
        constexpr float ClockDrift = 1.001f;

        // Moves kept waiting against the next late packet. One already covers packets that come a frame early or late.
        constexpr int32 SpareMoves = 1;
        constexpr float WaitingWindowSeconds = 1.0f;

        // With more waiting than this a character is shown too late to play against, so it is caught up at once.
        constexpr float MaxWaitingSeconds = 0.15f;

        // How long a client may send no moves before the host steps its character without them, or it would hang in the air and shrug off a shove.
        constexpr float MaxSilentSeconds = 0.25f;

        constexpr uint32 MoveCountBits = 6;
        static_assert(MaxMovesPerUpload < (1u << MoveCountBits));

        // Older unconfirmed moves than this are dropped, which only happens when the host stops answering.
        constexpr uint32 MaxPendingMoves = 240;

        // Below these the client agrees with the host, since the wire carries millimeters and centimeters per second.
        constexpr float PositionTolerance = 0.02f;

        constexpr float VelocityTolerance = 0.1f;

        int8 QuantizeAxis(float Value)
        {
            return (int8)Math::Clamp((int32)Math::Round(Math::Clamp(Value, -1.0f, 1.0f) * 127.0f), -127, 127);
        }

        uint16 QuantizeYaw(float Degrees)
        {
            float Wrapped = std::fmod(Degrees, 360.0f);
            if (Wrapped < 0.0f)
            {
                Wrapped += 360.0f;
            }
            return (uint16)((uint32)Math::Round(Wrapped * (65536.0f / 360.0f)) & 0xFFFF);
        }

        float YawDegrees(uint16 Yaw)
        {
            return (float)Yaw * (360.0f / 65536.0f);
        }

        Physics::FCharacterMoveInput ToInput(const FNetMoveCommand& Command, float MoveSpeed = 0.0f, float SprintSpeed = 0.0f)
        {
            Physics::FCharacterMoveInput Input;
            const FVector3 Move((float)Command.MoveX / 127.0f, 0.0f, (float)Command.MoveZ / 127.0f);
            const float Magnitude = Math::Length(Move);
            if (Magnitude > 1.0e-3f)
            {
                Input.Direction = Move / Magnitude;
                Input.Throttle  = Math::Min(Magnitude, 1.0f);
                Input.bHasMove  = true;
            }
            Input.LookYaw   = YawDegrees(Command.Yaw);
            Input.MoveSpeed = MoveSpeed;
            Input.SprintSpeed = SprintSpeed;
            Input.Buttons   = Command.Buttons;
            Input.bJump     = Command.bJump;
            Input.bCrouch   = Command.bCrouch;
            return Input;
        }

        bool IsCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            return Registry.HasAll<SCharacterPhysicsComponent, SCharacterMovementComponent, SCharacterControllerComponent>(Entity);
        }

        uint32 GuidOf(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SNetworkComponent* Net = Entity != ECS::NullEntity && Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity) : nullptr;
            return Net != nullptr ? Net->NetGUID.Value : 0;
        }

        void SerializeQuantized(FNetArchive& Ar, float& Value, float Quantum)
        {
            uint64 Packed = Ar.IsWriting() ? ZigZag(static_cast<int32>(Math::Round(Value / Quantum))) : 0u;
            Ar.SerializePacked(Packed, 32);
            if (Ar.IsReading()) { Value = static_cast<float>(UnZigZag(static_cast<uint32>(Packed))) * Quantum; }
        }

        void SerializeQuantized(FNetArchive& Ar, FVector3& Value, float Quantum)
        {
            SerializeQuantized(Ar, Value.x, Quantum);
            SerializeQuantized(Ar, Value.y, Quantum);
            SerializeQuantized(Ar, Value.z, Quantum);
        }

        // On ground with an id, where it is and how fast it goes are told against that ground.
        void SerializeState(FNetArchive& Ar, Physics::FCharacterNetState& State, uint32& GroundGuid)
        {
            constexpr float kMillimeter = 0.001f;
            constexpr float kCentimeter = 0.01f;

            bool bTethered = State.TetherLength > 0.0f;
            bool bCarried  = GroundGuid != 0;
            Ar.SerializeBit(State.bGrounded);
            Ar.SerializeBit(State.bCrouched);
            Ar.SerializeBit(State.bVaulting);
            Ar.SerializeBit(bTethered);
            Ar.SerializeBit(bCarried);
            if (bCarried)
            {
                if (Ar.IsWriting()) { Net::WriteNetGuid(Ar, GroundGuid); } else { GroundGuid = Net::ReadNetGuid(Ar); }
                State.Velocity      -= State.GroundVelocity;
                State.GroundVelocity = FVector3(0.0f);
            }
            SerializeQuantized(Ar, bCarried ? State.GroundSpot : State.Position, kMillimeter);
            SerializeQuantized(Ar, State.Velocity, kCentimeter);
            uint64 Jumps = static_cast<uint64>(Math::Max(State.JumpCount, 0));
            Ar.SerializePacked(Jumps, 32);
            State.JumpCount = static_cast<int32>(Jumps);
            if (bTethered)
            {
                SerializeQuantized(Ar, State.TetherLength, kMillimeter);
                SerializeQuantized(Ar, State.TetherAnchor, kMillimeter);
            }
            if (State.bVaulting)
            {
                SerializeQuantized(Ar, State.VaultTo, kMillimeter);
                SerializeQuantized(Ar, State.VaultTop, kMillimeter);
            }
        }

        // The short way around, which for a turning view is a handful of bits.
        void SerializeTurn(FNetArchive& Ar, uint16& Angle)
        {
            uint64 Packed = Ar.IsWriting() ? ZigZag(static_cast<int16>(Angle)) : 0u;
            Ar.SerializePacked(Packed, 16);
            Angle = static_cast<uint16>(UnZigZag(static_cast<uint16>(Packed)));
        }

        // One move against the one before it, which a held key and a still mouse repeat exactly. A reader passes the one before as Move.
        void SerializeMove(FNetArchive& Ar, FNetMoveCommand& Move, const FNetMoveCommand& Before)
        {
            bool bWalks   = Move.MoveX != Before.MoveX || Move.MoveZ != Before.MoveZ;
            bool bLooks   = Move.Yaw != Before.Yaw || Move.Pitch != Before.Pitch;
            bool bPresses = Move.Buttons != Before.Buttons || Move.bJump != Before.bJump || Move.bCrouch != Before.bCrouch;
            bool bNews    = bWalks || bLooks || bPresses;
            Ar.SerializeBit(bNews);
            if (!bNews)
            {
                return;
            }
            Ar.SerializeBit(bWalks);
            Ar.SerializeBit(bLooks);
            Ar.SerializeBit(bPresses);
            if (bWalks)
            {
                Ar.SerializeBits(&Move.MoveX, 8);
                Ar.SerializeBits(&Move.MoveZ, 8);
            }
            if (bLooks)
            {
                uint16 Yaw   = static_cast<uint16>(Move.Yaw - Before.Yaw);
                uint16 Pitch = static_cast<uint16>(Move.Pitch - Before.Pitch);
                SerializeTurn(Ar, Yaw);
                SerializeTurn(Ar, Pitch);
                Move.Yaw   = static_cast<uint16>(Before.Yaw + Yaw);
                Move.Pitch = static_cast<int16>(Before.Pitch + Pitch);
            }
            if (bPresses)
            {
                uint64 Buttons = Move.Buttons;
                Ar.SerializePacked(Buttons, 32);
                Ar.SerializeBit(Move.bJump);
                Ar.SerializeBit(Move.bCrouch);
                Move.Buttons = static_cast<uint32>(Buttons);
            }
        }

        void TakeNextMove(FNetPredictionServer& Guest, SCharacterControllerComponent& Controller)
        {
            Guest.Last = Guest.Waiting[0];
            Guest.Waiting.RemoveAt(0);

            // Moves that slid out of the upload window are gone, so the host resyncs here and its next ack rebaselines the client.
            if (Guest.Last.Seq > Guest.LastProcessed + 1)
            {
                Guest.SkippedMoves += Guest.Last.Seq - Guest.LastProcessed - 1;
                LOG_WARN_ONCE("[Net][Predict] Host skipped moves {} to {} that fell out of the upload window", Guest.LastProcessed + 1, Guest.Last.Seq - 1);
            }
            Guest.LastProcessed = Guest.Last.Seq;
            Guest.Budget        = Math::Max(Guest.Budget - 1.0f, 0.0f);
            Guest.bStepped      = true;

            Controller.LookInput.x     = YawDegrees(Guest.Last.Yaw);
            Controller.LookInput.y     = PitchDegrees(Guest.Last.Pitch);
            Controller.Buttons         = Guest.Last.Buttons;
            Controller.bWantsToCrouch  = Guest.Last.bCrouch;
        }

        // Host, gives each client's character its next move for the step about to run.
        void CommandGuest(ECS::FEntity Entity, FNetPredictionServer& Guest, SCharacterControllerComponent& Controller, Physics::IPhysicsScene& Scene, float FixedDt)
        {
            Guest.bStepped = false;
            if (!Guest.Waiting.IsEmpty())
            {
                TakeNextMove(Guest, Controller);
                Guest.SilentSeconds = 0.0f;
                Scene.CommandCharacter(Entity, ToInput(Guest.Last));
            }
            else if (Guest.LastProcessed != 0 && (Guest.SilentSeconds += FixedDt) > MaxSilentSeconds)
            {
                FNetMoveCommand Idle;
                Idle.Yaw     = Guest.Last.Yaw;
                Idle.bCrouch = Guest.Last.bCrouch;
                Guest.Budget = Math::Max(Guest.Budget - 1.0f, 0.0f);
                Scene.CommandCharacter(Entity, ToInput(Idle));
            }

            Guest.Fewest         = Math::Min(Guest.Fewest, Guest.Waiting.Num());
            Guest.WindowSeconds += FixedDt;
            if (Guest.WindowSeconds >= WaitingWindowSeconds)
            {
                Guest.Surplus       = Math::Max(Guest.Fewest - SpareMoves, 0);
                Guest.Fewest        = TNumericLimits<int32>::Max();
                Guest.WindowSeconds = 0.0f;
            }
        }

        // Host, after the step. Moves that came late are worked off one a step, so nobody sees the character leap.
        void CatchGuestUp(ECS::FEntity Entity, FNetPredictionServer& Guest, SCharacterControllerComponent& Controller, Physics::IPhysicsScene& Scene, float FixedDt)
        {
            const int32 Most = Math::Max(static_cast<int32>(MaxWaitingSeconds / FixedDt), SpareMoves);
            if (Guest.Budget >= 1.0f && !Guest.Waiting.IsEmpty() && (Guest.Surplus > 0 || Guest.Waiting.Num() > Most))
            {
                TakeNextMove(Guest, Controller);
                Guest.Surplus = Math::Max(Guest.Surplus - 1, 0);
                Physics::FCharacterMoveInput Input = ToInput(Guest.Last);
                Input.bGroundHeld = true;
                Scene.SimulateCharacterStep(Entity, Input, FixedDt, false);
            }
            // With no time left to step them in, they would only keep the character shown late.
            const int32 Untimely = Guest.Budget < 1.0f ? Math::Max(Guest.Waiting.Num() - Most, Math::Min(Guest.Surplus, Guest.Waiting.Num())) : 0;
            if (Untimely > 0)
            {
                Guest.Waiting.RemoveAt(0, Untimely);
                Guest.Surplus = 0;
            }
            if (Guest.bStepped)
            {
                Guest.bAckPending = Scene.GetCharacterNetState(Entity, Guest.AckState);
            }
        }
    }

    bool IsPredictedCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return IsCharacter(Registry, Entity);
    }

    float FixedStepOf(CWorld* World)
    {
        return 1.0f / Math::Max(10.0f, World->GetDefaultWorldSettings().PhysicsHz);
    }

    FNetMoveCommand MakeMoveCommand(uint32 Seq, const FVector3& Move, float YawDegrees, uint32 Buttons)
    {
        FNetMoveCommand Command;
        Command.Seq     = Seq;
        Command.MoveX   = QuantizeAxis(Move.x);
        Command.MoveZ   = QuantizeAxis(Move.z);
        Command.Yaw     = QuantizeYaw(YawDegrees);
        Command.Buttons = Buttons;
        return Command;
    }

    float PitchDegrees(int16 Pitch)
    {
        return ClampViewPitch((float)Pitch / 100.0f);
    }

    void ForgetLostCharacters(ECS::FRegistry& Registry)
    {
        TVector<ECS::FEntity> Lost;
        for (ECS::FEntity Entity : Registry.View<ECS::Read<FNetCharacterDrive>>())
        {
            if (!IsCharacter(Registry, Entity))
            {
                Lost.Add(Entity);
            }
        }
        for (ECS::FEntity Entity : Lost)
        {
            Registry.Remove<FNetCharacterDrive, FNetPredictionClient>(Entity);
            // Who moves it has changed, which its role follows.
            (void)Registry.TryGet<ECS::Write<SNetworkComponent>>(Entity);
        }
    }

    void RefreshDrives(CWorld* World, ECS::FRegistry& Registry, bool bServer)
    {
        Physics::IPhysicsScene* Scene = World->GetPhysicsScene();
        if (Scene == nullptr)
        {
            return;
        }
        ForgetLostCharacters(Registry);
        const FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
        const uint32 Self = State != nullptr ? State->LocalPeerId : 0;

        TVector<ECS::FEntity> Characters;
        for (ECS::FEntity Entity : Registry.View<ECS::Read<SCharacterPhysicsComponent>, ECS::Read<SNetworkComponent>>())
        {
            if (IsCharacter(Registry, Entity))
            {
                Characters.Add(Entity);
                if (!Registry.HasAny<FNetCharacterDrive>(Entity)) { (void)Registry.TryGet<ECS::Write<SNetworkComponent>>(Entity); }
            }
        }

        for (ECS::FEntity Entity : Characters)
        {
            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            const bool bMine = !bServer && Self != 0 && Net.OwningConnectionId == Self;
            Physics::ECharacterNetDrive Drive;
            if (bServer)
            {
                Drive = Net.OwningConnectionId != 0 ? Physics::ECharacterNetDrive::Commands : Physics::ECharacterNetDrive::Simulated;
            }
            else
            {
                Drive = bMine ? Physics::ECharacterNetDrive::Simulated : Physics::ECharacterNetDrive::FollowTransform;
            }

            FNetCharacterDrive& Applied = Registry.GetOrEmplace<FNetCharacterDrive>(Entity);
            if (Applied.Drive != (uint8)Drive)
            {
                // The capsule may not exist on the frame the entity arrived, so the drive is retried until it does.
                Physics::FCharacterNetState Probe;
                if (!Scene->GetCharacterNetState(Entity, Probe))
                {
                    continue;
                }
                Scene->SetCharacterNetDrive(Entity, Drive);
                Applied.Drive = (uint8)Drive;

                if (bMine)
                {
                    FNetPredictionClient& Prediction = Registry.EmplaceOrReplace<FNetPredictionClient>(Entity);
                    Prediction.NextSeq   = State->NextMoveSeq;
                    Prediction.LastAcked = State->NextMoveSeq - 1;
                }
                else
                {
                    Registry.Remove<FNetPredictionClient>(Entity);
                }
            }
            RefreshServerPrediction(Registry, Entity, bServer ? Net.OwningConnectionId : 0);
        }
    }

    void RefreshServerPrediction(ECS::FRegistry& Registry, ECS::FEntity Entity, uint32 OwningConnectionId)
    {
        if (OwningConnectionId == 0)
        {
            Registry.Remove<FNetPredictionServer>(Entity);
            return;
        }

        const FNetPredictionServer* Existing = Registry.TryGet<ECS::Read<FNetPredictionServer>>(Entity);
        if (Existing != nullptr && Existing->OwningConnectionId == OwningConnectionId)
        {
            return;
        }
        Registry.EmplaceOrReplace<FNetPredictionServer>(Entity).OwningConnectionId = OwningConnectionId;
    }

    namespace
    {
        // Client, turns what its own characters are about to step into moves, and keeps what came of each.
        void RecordMoves(ECS::FRegistry& Registry, Physics::IPhysicsScene& Scene, bool bAfter)
        {
            FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
            auto View = Registry.View<ECS::Write<FNetPredictionClient>>();
            for (ECS::FEntity Entity : View)
            {
                FNetPredictionClient& Prediction = Registry.Get<ECS::Write<FNetPredictionClient>>(Entity);
                SCharacterMovementComponent* Movement = Registry.TryGet<ECS::Write<SCharacterMovementComponent>>(Entity);
                const SCharacterControllerComponent* Controller = Registry.TryGet<ECS::Read<SCharacterControllerComponent>>(Entity);
                if (Movement == nullptr || Controller == nullptr)
                {
                    continue;
                }

                if (bAfter)
                {
                    if (!Prediction.Pending.IsEmpty() && !Prediction.Pending.Last().bHasAfter)
                    {
                        Prediction.Pending.Last().bHasAfter = Scene.GetCharacterNetState(Entity, Prediction.Pending.Last().After);
                    }
                    continue;
                }

                FNetMoveCommand Command;
                Command.Seq = Prediction.NextSeq++;
                if (State != nullptr)
                {
                    State->NextMoveSeq = Math::Max(State->NextMoveSeq, Prediction.NextSeq);
                }
                const FVector3 Move = Movement->bHasPendingMoveInput
                    ? Movement->PendingMoveDirection * Movement->PendingMoveThrottle : FVector3(0.0f);
                Command.MoveX   = QuantizeAxis(Move.x);
                Command.MoveZ   = QuantizeAxis(Move.z);
                Command.Yaw     = QuantizeYaw(Movement->PendingLookYaw);
                Command.Pitch   = (int16)Math::Clamp((int32)Math::Round(Controller->LookInput.y * 100.0f), -32767, 32767);
                Command.Buttons = Controller->Buttons;
                Command.bJump   = Movement->bPendingJump;
                Command.bCrouch = Movement->bWantsToCrouch;

                // This peer steps on what the host will receive, so the two runs agree to the bit.
                const Physics::FCharacterMoveInput Input = ToInput(Command);
                Movement->PendingMoveDirection = Input.Direction;
                Movement->PendingMoveThrottle  = Input.Throttle;
                Movement->bHasPendingMoveInput = Input.bHasMove;
                Movement->PendingLookYaw       = Input.LookYaw;

                if (static_cast<uint32>(Prediction.Pending.Num()) >= MaxPendingMoves)
                {
                    Prediction.Pending.RemoveAt(0);
                }
                Prediction.Pending.Add(FPredictedMove{ Command, Movement->MoveSpeed, Movement->SprintSpeed, {}, false });
            }
        }
    }

    void OnCharacterStep(ECS::FRegistry& Registry, Physics::IPhysicsScene& Scene, float FixedDt, bool bAfter)
    {
        RecordMoves(Registry, Scene, bAfter);
        for (ECS::FEntity Entity : Registry.View<ECS::Write<FNetPredictionServer>, ECS::Write<SCharacterControllerComponent>>())
        {
            FNetPredictionServer& Guest = Registry.Get<ECS::Write<FNetPredictionServer>>(Entity);
            SCharacterControllerComponent& Controller = Registry.Get<ECS::Write<SCharacterControllerComponent>>(Entity);
            bAfter ? CatchGuestUp(Entity, Guest, Controller, Scene, FixedDt) : CommandGuest(Entity, Guest, Controller, Scene, FixedDt);
        }
    }

    void WriteMoveCommands(TVector<uint8>& Buffer, uint32 Guid, const FNetMoveCommand* Commands, uint32 Count)
    {
        FNetArchive Writer(Buffer);
        uint8 Type = static_cast<uint8>(ENetMessage::MoveCommands);
        Writer << Type;
        Net::WriteNetGuid(Writer, Guid);
        WriteVarUInt(Writer, Count > 0 ? Commands[0].Seq : 0);
        Writer.SerializeBits(&Count, MoveCountBits);

        FNetMoveCommand Before;
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            FNetMoveCommand Move = Commands[Index];
            SerializeMove(Writer, Move, Before);
            Before = Move;
        }
    }

    bool ReadMoveCommands(const uint8* Data, SIZE_T Size, uint32& OutGuid, TVector<FNetMoveCommand>& OutCommands)
    {
        FNetArchive Reader(Data, Size);
        uint8 Type = 0;
        Reader << Type;
        OutGuid = Net::ReadNetGuid(Reader);
        const uint32 FirstSeq = ReadVarUInt(Reader);
        uint32 Count = 0;
        Reader.SerializeBits(&Count, MoveCountBits);
        if (Reader.HasError() || Count > MaxMovesPerUpload)
        {
            return false;
        }

        OutCommands.Reset();
        FNetMoveCommand Move;
        for (uint32 Index = 0; Index < Count && !Reader.HasError(); ++Index)
        {
            const FNetMoveCommand Before = Move;
            SerializeMove(Reader, Move, Before);
            Move.Seq = FirstSeq + Index;
            OutCommands.Add(Move);
        }
        return !Reader.HasError();
    }

    void SendCommands(ECS::FRegistry& Registry, FNetWorldState& State, double Now)
    {
        // For a character that stops being simulated before the host has confirmed its last moves.
        constexpr double kRepeatSeconds = 0.1;

        auto View = Registry.View<ECS::Write<FNetPredictionClient>, ECS::Read<SNetworkComponent>>();
        for (ECS::FEntity Entity : View)
        {
            FNetPredictionClient& Prediction = Registry.Get<ECS::Write<FNetPredictionClient>>(Entity);
            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            if (Prediction.Pending.IsEmpty() || Net.NetGUID.Value == 0)
            {
                continue;
            }
            // Frames come faster than steps, and one without a new step has nothing the last upload did not say.
            const uint32 Newest = Prediction.Pending.Last().Command.Seq;
            if (Newest == Prediction.LastSent && Now - Prediction.SentAt < kRepeatSeconds)
            {
                continue;
            }
            Prediction.LastSent = Newest;
            Prediction.SentAt   = Now;

            const uint32 Count = Math::Min((uint32)Prediction.Pending.Num(), MaxMovesPerUpload);

            const uint32 First = (uint32)Prediction.Pending.Num() - Count;

            TVector<FNetMoveCommand>& Upload = State.ReplicationScratch.MoveCommands;
            Upload.Reset();
            for (uint32 Index = First; Index < (uint32)Prediction.Pending.Num(); ++Index)
            {
                Upload.Add(Prediction.Pending[Index].Command);
            }
            TVector<uint8>& Buffer = State.ReplicationScratch.Buffer;
            Buffer.Reset();
            WriteMoveCommands(Buffer, Net.NetGUID.Value, Upload.GetData(), Count);
            Net::SendFramed(*State.Transport, State.ServerConnection, Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()), 1, ESendMode::UnreliableSequenced);
        }
    }

    void ReceiveCommands(ECS::FRegistry& Registry, uint32 Sender, const uint8* Data, SIZE_T Size)
    {
        FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>();
        if (State == nullptr)
        {
            return;
        }

        uint32 Guid = 0;
        TVector<FNetMoveCommand>& Commands = State->ReplicationScratch.MoveCommands;
        if (!ReadMoveCommands(Data, Size, Guid, Commands))
        {
            return;
        }

        const ECS::FEntity Entity = State->GuidTable.Find(SNetGUID{ Guid });
        if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
        {
            return;
        }
        const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Entity);
        FNetPredictionServer* Guest = Registry.TryGet<ECS::Write<FNetPredictionServer>>(Entity);
        if (Net == nullptr || Net->OwningConnectionId != Sender || Guest == nullptr)
        {
            return;
        }

        // Each upload repeats what the host had not confirmed, so only what is newer than the last one joins the line.
        for (const FNetMoveCommand& Command : Commands)
        {
            if (Command.Seq > (Guest->Waiting.IsEmpty() ? Guest->LastProcessed : Guest->Waiting.Last().Seq))
            {
                Guest->Waiting.Add(Command);
            }
        }
        if (const int32 Excess = Guest->Waiting.Num() - static_cast<int32>(MaxMovesPerUpload); Excess > 0)
        {
            Guest->Waiting.RemoveAt(0, Excess);
        }
    }

    void TickBudgets(ECS::FRegistry& Registry, float FixedDt, float DeltaTime)
    {
        const float Cap = MaxBudgetSeconds / FixedDt + 4.0f;
        const float Refill = DeltaTime * ClockDrift / FixedDt;
        for (ECS::FEntity Entity : Registry.View<ECS::Write<FNetPredictionServer>>())
        {
            FNetPredictionServer& Guest = Registry.Get<ECS::Write<FNetPredictionServer>>(Entity);
            Guest.Budget = Math::Min(Guest.Budget + Refill, Cap);
        }
    }

    void WriteMoveAck(TVector<uint8>& Buffer, uint32 Guid, uint32 Seq, const Physics::FCharacterNetState& State, uint32 GroundGuid)
    {
        FNetArchive Writer(Buffer);
        uint8 Type = static_cast<uint8>(ENetMessage::MoveAck);
        Writer << Type;
        Net::WriteNetGuid(Writer, Guid);
        WriteVarUInt(Writer, Seq);
        Physics::FCharacterNetState Told = State;
        SerializeState(Writer, Told, GroundGuid);
    }

    void SendAcks(ECS::FRegistry& Registry, FNetWorldState& State, float DeltaTime)
    {
        const CNetworkSettings* Settings = GetDefault<CNetworkSettings>();
        const float AckInterval = 1.0f / Math::Max(Settings != nullptr ? Settings->MoveAckRate : 20.0f, 1.0f);

        auto View = Registry.View<ECS::Write<FNetPredictionServer>, ECS::Read<SNetworkComponent>>();
        for (ECS::FEntity Entity : View)
        {
            FNetPredictionServer& Prediction = Registry.Get<ECS::Write<FNetPredictionServer>>(Entity);
            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            Prediction.TimeSinceAck += DeltaTime;
            if (!Prediction.bAckPending || Prediction.TimeSinceAck < AckInterval || Net.OwningConnectionId == 0 || Net.NetGUID.Value == 0)
            {
                continue;
            }
            Prediction.bAckPending  = false;
            Prediction.TimeSinceAck = 0.0f;

            TVector<uint8>& Buffer = State.ReplicationScratch.Buffer;
            Buffer.Reset();
            WriteMoveAck(Buffer, Net.NetGUID.Value, Prediction.LastProcessed, Prediction.AckState, GuidOf(Registry, Prediction.AckState.Ground));
            Net::SendFramed(*State.Transport, FConnectionHandle{ Net.OwningConnectionId }, Buffer.GetData(), static_cast<SIZE_T>(Buffer.Num()), 1, ESendMode::UnreliableSequenced);
        }
    }

    void ReceiveAck(ECS::FRegistry& Registry, FNetWorldState& State, Physics::IPhysicsScene& Scene, float FixedDt, const uint8* Data, SIZE_T Size)
    {
        FNetArchive Reader(Data, Size);
        uint8 Type = 0;
        Reader << Type;
        const uint32 Guid = Net::ReadNetGuid(Reader);
        const uint32 Seq  = ReadVarUInt(Reader);
        Physics::FCharacterNetState Host;
        uint32 GroundGuid = 0;
        SerializeState(Reader, Host, GroundGuid);
        if (Reader.HasError())
        {
            return;
        }

        const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
        FNetPredictionClient* Prediction = (Entity != ECS::NullEntity && Registry.IsValid(Entity))
            ? Registry.TryGet<ECS::Write<FNetPredictionClient>>(Entity) : nullptr;
        if (Prediction == nullptr || Seq <= Prediction->LastAcked)
        {
            return;
        }

        int32 Index = Constants::kIndexNone;
        for (int32 Candidate = 0; Candidate < Prediction->Pending.Num(); ++Candidate)
        {
            if (Prediction->Pending[Candidate].Command.Seq == Seq)
            {
                Index = Candidate;
                break;
            }
        }
        Prediction->LastAcked = Seq;
        if (Index == Constants::kIndexNone || !Prediction->Pending[Index].bHasAfter)
        {
            return;
        }

        // The host's ground may be somewhere else here, so on the same ground only the place on it counts.
        const Physics::FCharacterNetState& Predicted = Prediction->Pending[Index].After;
        const bool bCarried = GroundGuid != 0;
        Host.Ground = bCarried ? State.GuidTable.Find(SNetGUID{ GroundGuid }) : ECS::NullEntity;
        const bool bKnowsGround   = !bCarried || Host.Ground != ECS::NullEntity;
        const float PositionError = Math::Length(bCarried ? Predicted.GroundSpot - Host.GroundSpot : Predicted.Position - Host.Position);
        const float VelocityError = Math::Length(Predicted.Velocity - (bCarried ? Predicted.GroundVelocity : FVector3(0.0f)) - Host.Velocity);
        const bool bAgrees = GuidOf(Registry, Predicted.Ground) == GroundGuid
            && PositionError <= PositionTolerance
            && VelocityError <= VelocityTolerance
            && Predicted.bGrounded == Host.bGrounded
            && Predicted.bCrouched == Host.bCrouched
            && Predicted.JumpCount == Host.JumpCount
            && Math::Abs(Predicted.TetherLength - Host.TetherLength) <= PositionTolerance
            && Predicted.bVaulting == Host.bVaulting;

        if (!bAgrees && bKnowsGround)
        {
            // Rewind to what the host computed, then replay every move it has not seen yet on top of it.
            Host.Rotation     = Predicted.Rotation;
            Host.GroundNormal = Predicted.GroundNormal;
            Scene.EaseCharacter(Entity, [&]
            {
                Scene.SetCharacterNetState(Entity, Host);
                for (int32 Later = Index + 1; Later < Prediction->Pending.Num(); ++Later)
                {
                    FPredictedMove& Move = Prediction->Pending[Later];
                    Physics::FCharacterMoveInput Input = ToInput(Move.Command, Move.MoveSpeed, Move.SprintSpeed);
                    Input.bGroundHeld = true;
                    Scene.SimulateCharacterStep(Entity, Input, FixedDt, true);
                    Move.bHasAfter = Scene.GetCharacterNetState(Entity, Move.After);
                }
            });

            if (++Prediction->Corrections <= 5 || (Prediction->Corrections % 100) == 0)
            {
                LOG_DISPLAY("[Net][Predict] Correction {} on move {}, off by {:.3f} m, velocity {:.3f} m/s, grounded {}/{}, jumps {}/{}",
                    Prediction->Corrections, Seq, PositionError, VelocityError, Predicted.bGrounded, Host.bGrounded,
                    Predicted.JumpCount, Host.JumpCount);
            }
        }

        Prediction->Pending.RemoveAt(0, Index + 1);
    }
}
