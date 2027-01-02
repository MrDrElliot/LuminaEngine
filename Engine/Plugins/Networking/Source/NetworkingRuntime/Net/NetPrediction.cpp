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
        // A client may run this far ahead of real time before its extra moves wait for the next frame.
        constexpr float MaxBudgetSeconds = 0.25f;

        // A lagging client may run this much faster than real time while it works off budget the cap clipped.
        constexpr float CatchUpRate = 0.5f;

        // Older unconfirmed moves than this are dropped, which only happens when the host stops answering.
        constexpr uint32 MaxPendingMoves = 240;

        // Below these the client agrees with the host, since the wire carries millimeters and centimeters per second.
        constexpr float PositionTolerance = 0.02f;
        constexpr float VelocityTolerance = 0.1f;
        constexpr float TetherUnits = 1000.0f;
        constexpr uint8 kGroundedFlag = 1 << 0;
        constexpr uint8 kVaultingFlag = 1 << 1;

        // A crowd shoves the two copies slightly differently every step, and snapping to each difference shakes the view.
        constexpr float EasedCorrection = 0.5f;
        constexpr float EasedShare      = 0.35f;

        enum ECommandBits : uint8
        {
            Cmd_Jump        = 1 << 0,
            Cmd_SameMove    = 1 << 1,
            Cmd_SameLook    = 1 << 2,
            Cmd_SameButtons = 1 << 3,
        };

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

        Physics::FCharacterMoveInput ToInput(const FNetMoveCommand& Command, float MoveSpeed)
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
            Input.Buttons   = Command.Buttons;
            Input.bJump     = Command.bJump;
            return Input;
        }

        bool IsCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            return Registry.HasAll<SCharacterPhysicsComponent, SCharacterMovementComponent, SCharacterControllerComponent>(Entity);
        }

        void WriteState(FNetArchive& Writer, const Physics::FCharacterNetState& State)
        {
            NetQuantize::FQuantizedVector::FromVector(State.Position).Write(Writer);
            WriteVarUInt(Writer, ZigZag((int32)Math::Round(State.Velocity.x * 100.0f)));
            WriteVarUInt(Writer, ZigZag((int32)Math::Round(State.Velocity.y * 100.0f)));
            WriteVarUInt(Writer, ZigZag((int32)Math::Round(State.Velocity.z * 100.0f)));
            uint8 Flags = (State.bGrounded ? kGroundedFlag : 0) | (State.bVaulting ? kVaultingFlag : 0);
            Writer << Flags;
            WriteVarUInt(Writer, (uint32)Math::Max(State.JumpCount, 0));
            const uint32 Tether = (uint32)Math::Max((int32)Math::Round(State.TetherLength * TetherUnits), 0);
            WriteVarUInt(Writer, Tether);
            if (Tether > 0)
            {
                NetQuantize::FQuantizedVector::FromVector(State.TetherAnchor).Write(Writer);
            }
            if (State.bVaulting)
            {
                NetQuantize::FQuantizedVector::FromVector(State.VaultTo).Write(Writer);
                float Top = State.VaultTop;
                Writer << Top;
            }
        }

        void ReadState(FNetArchive& Reader, Physics::FCharacterNetState& State)
        {
            NetQuantize::FQuantizedVector Position;
            Position.Read(Reader);
            State.Position = Position.ToVector();
            State.Velocity.x = (float)UnZigZag(ReadVarUInt(Reader)) / 100.0f;
            State.Velocity.y = (float)UnZigZag(ReadVarUInt(Reader)) / 100.0f;
            State.Velocity.z = (float)UnZigZag(ReadVarUInt(Reader)) / 100.0f;
            uint8 Flags = 0;
            Reader << Flags;
            State.bGrounded = (Flags & kGroundedFlag) != 0;
            State.bVaulting = (Flags & kVaultingFlag) != 0;
            State.JumpCount = (int32)ReadVarUInt(Reader);
            const uint32 Tether = ReadVarUInt(Reader);
            State.TetherLength = (float)Tether / TetherUnits;
            if (Tether > 0)
            {
                NetQuantize::FQuantizedVector Anchor;
                Anchor.Read(Reader);
                State.TetherAnchor = Anchor.ToVector();
            }
            if (State.bVaulting)
            {
                NetQuantize::FQuantizedVector To;
                To.Read(Reader);
                State.VaultTo = To.ToVector();
                Reader << State.VaultTop;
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

        TVector<ECS::FEntity> Characters;
        for (ECS::FEntity Entity : Registry.View<ECS::Read<SCharacterPhysicsComponent>, ECS::Read<SNetworkComponent>>())
        {
            if (IsCharacter(Registry, Entity))
            {
                Characters.Add(Entity);
            }
        }

        for (ECS::FEntity Entity : Characters)
        {
            const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
            Physics::ECharacterNetDrive Drive;
            if (bServer)
            {
                Drive = Net.OwningConnectionId != 0 ? Physics::ECharacterNetDrive::Commands : Physics::ECharacterNetDrive::Simulated;
            }
            else
            {
                Drive = Net.LocalRole == ENetRole::AutonomousProxy ? Physics::ECharacterNetDrive::Simulated : Physics::ECharacterNetDrive::FollowTransform;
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

                if (!bServer && Net.LocalRole == ENetRole::AutonomousProxy)
                {
                    FNetPredictionClient& Prediction = Registry.EmplaceOrReplace<FNetPredictionClient>(Entity);
                    if (const FNetWorldState* State = Registry.Ctx().Find<FNetWorldState>())
                    {
                        Prediction.NextSeq   = State->NextMoveSeq;
                        Prediction.LastAcked = State->NextMoveSeq - 1;
                    }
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
        FNetPredictionServer& Prediction = Registry.EmplaceOrReplace<FNetPredictionServer>(Entity);
        Prediction.OwningConnectionId = OwningConnectionId;
        Prediction.Budget = 4.0f;
    }

    void OnCharacterStep(ECS::FRegistry& Registry, Physics::IPhysicsScene& Scene, bool bAfter)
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

            // This peer steps on what the host will receive, so the two runs agree to the bit.
            const Physics::FCharacterMoveInput Input = ToInput(Command, Movement->MoveSpeed);
            Movement->PendingMoveDirection = Input.Direction;
            Movement->PendingMoveThrottle  = Input.Throttle;
            Movement->bHasPendingMoveInput = Input.bHasMove;
            Movement->PendingLookYaw       = Input.LookYaw;

            if (static_cast<uint32>(Prediction.Pending.Num()) >= MaxPendingMoves)
            {
                Prediction.Pending.RemoveAt(0);
            }
            Prediction.Pending.Add(FPredictedMove{ Command, Movement->MoveSpeed, {}, false });
        }
    }

    void WriteMoveCommands(TVector<uint8>& Buffer, uint32 Guid, const FNetMoveCommand* Commands, uint32 Count)
    {
        FNetArchive Writer(Buffer);
        uint8 Type = static_cast<uint8>(ENetMessage::MoveCommands);
        Writer << Type;
        Net::WriteNetGuid(Writer, Guid);
        WriteVarUInt(Writer, Count > 0 ? Commands[0].Seq : 0);
        WriteVarUInt(Writer, Count);

        // Held input repeats every step, so each field is only written when it differs from the move before.
        const FNetMoveCommand* Previous = nullptr;
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            const FNetMoveCommand& Command = Commands[Index];
            const bool bSameMove    = Previous && Previous->MoveX == Command.MoveX && Previous->MoveZ == Command.MoveZ;
            const bool bSameLook    = Previous && Previous->Yaw == Command.Yaw && Previous->Pitch == Command.Pitch;
            const bool bSameButtons = Previous && Previous->Buttons == Command.Buttons;
            uint8 Bits = (Command.bJump ? Cmd_Jump : 0) | (bSameMove ? Cmd_SameMove : 0)
                       | (bSameLook ? Cmd_SameLook : 0) | (bSameButtons ? Cmd_SameButtons : 0);
            Writer << Bits;
            if (!bSameMove)
            {
                int8 X = Command.MoveX, Z = Command.MoveZ;
                Writer << X;
                Writer << Z;
            }
            if (!bSameLook)
            {
                uint16 Yaw = Command.Yaw;
                int16 Pitch = Command.Pitch;
                Writer << Yaw;
                Writer << Pitch;
            }
            if (!bSameButtons)
            {
                WriteVarUInt(Writer, Command.Buttons);
            }
            Previous = &Command;
        }
    }

    bool ReadMoveCommands(const uint8* Data, SIZE_T Size, uint32& OutGuid, TVector<FNetMoveCommand>& OutCommands)
    {
        FNetArchive Reader(Data, Size);
        uint8 Type = 0;
        Reader << Type;
        OutGuid = Net::ReadNetGuid(Reader);
        const uint32 FirstSeq = ReadVarUInt(Reader);
        const uint32 Count    = ReadVarUInt(Reader);
        if (Reader.HasError() || Count > MaxMovesPerUpload)
        {
            return false;
        }

        OutCommands.Reset();
        FNetMoveCommand Command;
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            uint8 Bits = 0;
            Reader << Bits;
            if (!(Bits & Cmd_SameMove))
            {
                Reader << Command.MoveX;
                Reader << Command.MoveZ;
            }
            if (!(Bits & Cmd_SameLook))
            {
                Reader << Command.Yaw;
                Reader << Command.Pitch;
            }
            if (!(Bits & Cmd_SameButtons))
            {
                Command.Buttons = ReadVarUInt(Reader);
            }
            Command.bJump = (Bits & Cmd_Jump) != 0;
            Command.Seq   = FirstSeq + Index;
            if (Reader.HasError())
            {
                return false;
            }
            OutCommands.Add(Command);
        }
        return true;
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

    void ReceiveCommands(ECS::FRegistry& Registry, Physics::IPhysicsScene& Scene, float FixedDt, uint32 Sender, const uint8* Data, SIZE_T Size)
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
        FNetPredictionServer* Prediction = Registry.TryGet<ECS::Write<FNetPredictionServer>>(Entity);
        SCharacterControllerComponent* Controller = Registry.TryGet<ECS::Write<SCharacterControllerComponent>>(Entity);
        if (Net == nullptr || Net->OwningConnectionId != Sender || Prediction == nullptr || Controller == nullptr)
        {
            return;
        }

        for (const FNetMoveCommand& Command : Commands)
        {
            if (Command.Seq <= Prediction->LastProcessed)
            {
                continue;
            }

            // Moves past the budget wait for the next upload, which carries the newest MaxMovesPerUpload unconfirmed moves.
            if (Prediction->Budget < 1.0f)
            {
                break;
            }
            Prediction->Budget -= 1.0f;

            // Moves that slid out of the upload window are gone, so the host resyncs here and its next ack rebaselines the client.
            if (Command.Seq > Prediction->LastProcessed + 1)
            {
                Prediction->SkippedMoves += Command.Seq - Prediction->LastProcessed - 1;
                LOG_WARN_ONCE("[Net][Predict] Host skipped moves {} to {} that fell out of the upload window", Prediction->LastProcessed + 1, Command.Seq - 1);
            }

            Controller->LookInput.x = YawDegrees(Command.Yaw);
            Controller->LookInput.y = PitchDegrees(Command.Pitch);
            Controller->Buttons     = Command.Buttons;

            Scene.SimulateCharacterStep(Entity, ToInput(Command, 0.0f), FixedDt, false);
            Prediction->LastProcessed = Command.Seq;
            Prediction->AckSeq        = Command.Seq;
            Prediction->bAckPending   = Scene.GetCharacterNetState(Entity, Prediction->AckState);
        }
    }

    void TickBudgets(ECS::FRegistry& Registry, float FixedDt, float DeltaTime)
    {
        const float Cap = MaxBudgetSeconds / FixedDt + 4.0f;
        const float Refill = DeltaTime / FixedDt;
        for (ECS::FEntity Entity : Registry.View<ECS::Write<FNetPredictionServer>>())
        {
            FNetPredictionServer& Prediction = Registry.Get<ECS::Write<FNetPredictionServer>>(Entity);

            // Refill alone matches the client's step rate, so only budget the cap clipped can drain a backlog, and never past real time.
            const float Grant = Math::Min(Prediction.CatchUp, Refill * CatchUpRate);
            const float Owed = Prediction.Budget + Refill + Grant;
            Prediction.Budget  = Math::Min(Owed, Cap);
            Prediction.CatchUp = Math::Min(Prediction.CatchUp - Grant + Owed - Prediction.Budget, (float)MaxMovesPerUpload);
        }
    }

    void WriteMoveAck(TVector<uint8>& Buffer, uint32 Guid, uint32 Seq, const Physics::FCharacterNetState& State)
    {
        FNetArchive Writer(Buffer);
        uint8 Type = static_cast<uint8>(ENetMessage::MoveAck);
        Writer << Type;
        Net::WriteNetGuid(Writer, Guid);
        WriteVarUInt(Writer, Seq);
        WriteState(Writer, State);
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
            WriteMoveAck(Buffer, Net.NetGUID.Value, Prediction.AckSeq, Prediction.AckState);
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
        ReadState(Reader, Host);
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

        const Physics::FCharacterNetState& Predicted = Prediction->Pending[Index].After;
        const bool bAgrees = Math::Length(Predicted.Position - Host.Position) <= PositionTolerance
            && Math::Length(Predicted.Velocity - Host.Velocity) <= VelocityTolerance
            && Predicted.bGrounded == Host.bGrounded
            && Predicted.JumpCount == Host.JumpCount
            && Math::Abs(Predicted.TetherLength - Host.TetherLength) <= PositionTolerance
            && Predicted.bVaulting == Host.bVaulting;

        if (!bAgrees)
        {
            // Rewind to what the host computed, then replay every move it has not seen yet on top of it.
            Physics::FCharacterNetState Shown;
            const bool bShown = Scene.GetCharacterNetState(Entity, Shown);
            Physics::FCharacterNetState Corrected = Predicted;
            Corrected.Position  = Host.Position;
            Corrected.Velocity  = Host.Velocity;
            Corrected.bGrounded = Host.bGrounded;
            Corrected.JumpCount = Host.JumpCount;
            Corrected.TetherLength = Host.TetherLength;
            Corrected.TetherAnchor = Host.TetherAnchor;
            Corrected.bVaulting = Host.bVaulting;
            Corrected.VaultTop = Host.VaultTop;
            Corrected.VaultTo = Host.VaultTo;
            Scene.SetCharacterNetState(Entity, Corrected);

            for (int32 Later = Index + 1; Later < Prediction->Pending.Num(); ++Later)
            {
                FPredictedMove& Move = Prediction->Pending[Later];
                Scene.SimulateCharacterStep(Entity, ToInput(Move.Command, Move.MoveSpeed), FixedDt, true);
                Move.bHasAfter = Scene.GetCharacterNetState(Entity, Move.After);
            }

            Physics::FCharacterNetState Now;
            if (bShown && Scene.GetCharacterNetState(Entity, Now) && Math::Length(Now.Position - Shown.Position) < EasedCorrection)
            {
                Now.Position = Math::Lerp(Shown.Position, Now.Position, EasedShare);
                Scene.SetCharacterNetState(Entity, Now);
            }

            if (++Prediction->Corrections <= 5 || (Prediction->Corrections % 100) == 0)
            {
                LOG_DISPLAY("[Net][Predict] Correction {} on move {}, off by {:.3f} m, velocity {:.3f} m/s, grounded {}/{}, jumps {}/{}",
                    Prediction->Corrections, Seq, Math::Length(Predicted.Position - Host.Position),
                    Math::Length(Predicted.Velocity - Host.Velocity), Predicted.bGrounded, Host.bGrounded,
                    Predicted.JumpCount, Host.JumpCount);
            }
        }

        Prediction->Pending.RemoveAt(0, Index + 1);
    }
}
