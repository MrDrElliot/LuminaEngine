#include "RuntimePCH.h"
#include "Networking/NetMessages.h"

#include <bit>
#include <cmath>

#include "Core/Math/Hash/Hash.h"
#include "Core/Math/Math.h"
#include "Core/Object/Class.h"
#include "Core/Serialization/NetArchive.h"
#include "Log/Log.h"
#include "Memory/Memory.h"
#include "Memory/Memcpy.h"
#include "Networking/NetworkEvents.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "World/ECS/EventQueue.h"

namespace Lumina
{
    namespace NetMessagesInternal
    {
        // Only a struct derived from SNetMessage may cross, so a peer cannot raise an engine event such as a session change.
        const CStruct* MessageStructOf(const ECS::FComponentTypeInfo& Info)
        {
            const CStruct* Struct = Info.GetStruct();
            return Struct != nullptr && Struct->IsChildOf(SNetMessage::StaticStruct()) ? Struct : nullptr;
        }

        FNetMessageTypes& MessageTypes()
        {
            return Scripting::FManagedTypeRegistry::Get().GetNetMessages();
        }
    }

    uint32 FNetMessageTypes::WireIdOf(const FName& Name, FStringView Fields)
    {
        size_t Id = Name.GetStableHash();
        Hash::HashCombine(Id, Name.GetNumber());
        Hash::HashCombine(Id, Hash::XXHash::GetHash64(Fields.GetData(), static_cast<size_t>(Fields.Len())));
        return static_cast<uint32>(Id);
    }

    void FNetMessageTypes::RegisterScript(ECS::FComponentTypeID TypeID, FScriptNetMessageLayout Layout, FStringView Fields)
    {
        Layout.WireId = WireIdOf(ECS::FComponentTypeRegistry::Get().GetInfo(TypeID).Name, Fields);
        TScopeLock Scope(Lock);
        FScriptNetMessageLayout& Held = Scripts[TypeID];
        ByWireId.Remove(Held.WireId);
        ByWireId.Add(Layout.WireId, TypeID);
        Held = Move(Layout);
    }

    bool FNetMessageTypes::FindScript(ECS::FComponentTypeID TypeID, FScriptNetMessageLayout& OutLayout) const
    {
        TScopeLock Scope(Lock);
        const FScriptNetMessageLayout* Layout = Scripts.Find(TypeID);
        if (Layout == nullptr)
        {
            return false;
        }
        OutLayout = *Layout;
        return true;
    }

    ECS::FComponentTypeID FNetMessageTypes::FindByWireId(uint32 WireId)
    {
        TScopeLock Scope(Lock);

        // C++ messages are only ever added, so each type is looked at once and an id from a hostile peer costs no search.
        const ECS::FComponentTypeRegistry& Types = ECS::FComponentTypeRegistry::Get();
        for (; NumTypesSeen < Types.Num(); ++NumTypesSeen)
        {
            const ECS::FComponentTypeID TypeID = static_cast<ECS::FComponentTypeID>(NumTypesSeen);
            const ECS::FComponentTypeInfo& Info = Types.GetInfo(TypeID);
            if (NetMessagesInternal::MessageStructOf(Info) != nullptr)
            {
                ByWireId.Add(WireIdOf(Info.Name), TypeID);
            }
        }
        const ECS::FComponentTypeID* Found = ByWireId.Find(WireId);
        return Found != nullptr ? *Found : ECS::InvalidComponentTypeID;
    }

    namespace NetMessagesInternal
    {
        // A scratch copy of one event at its own alignment, freed when it goes out of scope.
        struct FEventScratch
        {
            explicit FEventScratch(const ECS::FComponentTypeInfo& Info)
                : Data(Memory::Malloc(Math::Max(Info.Size, 1u), Math::Max(Info.Alignment, 1u)))
            {
            }

            ~FEventScratch()
            {
                Memory::Free(Data);
            }

            LE_NO_COPYMOVE(FEventScratch);

            void* Data;
        };

        // Packs the fields at Bytes, or fills them in on zeroed memory, each in no more bits than it needs.
        void SerializeFields(FNetArchive& Ar, uint8* Bytes, const FScriptNetMessageLayout& Layout, uint32 Size)
        {
            for (const FScriptNetField& Field : Layout.Fields)
            {
                const bool bWhole = Field.Kind == EScriptNetField::Bytes || Field.Kind == EScriptNetField::Name;
                if (Ar.HasError() || Field.Offset > Size || Field.Size > Size - Field.Offset || (!bWhole && Field.Size > sizeof(uint64)))
                {
                    Ar.SetHasError(true);
                    return;
                }

                uint8* const At = Bytes + Field.Offset;
                if (Field.Kind == EScriptNetField::Bytes)
                {
                    Ar.Serialize(At, Field.Size);
                    continue;
                }
                if (Field.Kind == EScriptNetField::Name)
                {
                    FName Name;
                    Memory::Memcpy(&Name, At, sizeof(FName));
                    Ar.SerializeName(Name);
                    Memory::Memcpy(At, &Name, sizeof(FName));
                    continue;
                }

                const uint32 TypeBits = Field.Size * 8u;
                uint64 Value = 0;
                Memory::Memcpy(&Value, At, Field.Size);
                switch (Field.Kind)
                {
                case EScriptNetField::Bits:
                    // Cut to the bits there are, a value the enum does not name would read as another.
                    if (Field.Bits < TypeBits && (Value >> Field.Bits) != 0) { Value = 0; }
                    Ar.SerializeBits(&Value, Field.Bits);
                    break;
                case EScriptNetField::Unsigned:
                    Ar.SerializePacked(Value, TypeBits);
                    break;
                case EScriptNetField::Signed:
                    Value = ZigZag(static_cast<int64>(Value << (64u - TypeBits)) >> (64u - TypeBits));
                    Ar.SerializePacked(Value, TypeBits);
                    Value = static_cast<uint64>(UnZigZag(Value));
                    break;
                case EScriptNetField::Real:
                    Ar.SerializeBits(&Value, TypeBits);
                    if (Ar.IsReading() && Ar.bFiniteOnly && !(TypeBits == 32u ? std::isfinite(std::bit_cast<float>(static_cast<uint32>(Value))) : std::isfinite(std::bit_cast<double>(Value))))
                    {
                        Ar.SetHasError(true);
                    }
                    break;
                default:
                    uint32 Entity = static_cast<uint32>(Value);
                    Ar.SerializeEntity(Entity);
                    Value = Entity;
                    break;
                }
                if (Ar.IsReading()) { Memory::Memcpy(At, &Value, Field.Size); }
            }
        }

        void WriteSender(uint8* Bytes, uint32 Offset, uint32 Size, uint32 Sender)
        {
            if (Offset + sizeof(uint32) <= Size)
            {
                Memory::Memcpy(Bytes + Offset, &Sender, sizeof(uint32));
            }
        }
    }

    bool NetMessages::Write(FNetArchive& Writer, ECS::FComponentTypeID TypeID, const void* Message)
    {
        using namespace NetMessagesInternal;

        const ECS::FComponentTypeInfo& Info = ECS::FComponentTypeRegistry::Get().GetInfo(TypeID);
        const CStruct* Struct = MessageStructOf(Info);
        FScriptNetMessageLayout Layout;
        if (Struct == nullptr && !MessageTypes().FindScript(TypeID, Layout))
        {
            LOG_WARN_ONCE("[Net] {} cannot be sent, since it neither derives from SNetMessage nor is a C# INetMessage.", *Info.Name.ToString());
            return false;
        }

        uint32 WireId = Struct != nullptr ? FNetMessageTypes::WireIdOf(Info.Name) : Layout.WireId;
        Writer.SerializeBits(&WireId, 32);
        if (Struct != nullptr)
        {
            Struct->NetSerializeAll(Writer, const_cast<void*>(Message));
        }
        else
        {
            SerializeFields(Writer, static_cast<uint8*>(const_cast<void*>(Message)), Layout, Info.Size);
        }
        return !Writer.HasError();
    }

    void NetMessages::Read(FNetArchive& Reader, ECS::FEventQueues& Events, uint32 Sender)
    {
        using namespace NetMessagesInternal;

        uint32 WireId = 0;
        Reader.SerializeBits(&WireId, 32);
        const ECS::FComponentTypeID TypeID = Reader.HasError() ? ECS::InvalidComponentTypeID : MessageTypes().FindByWireId(WireId);
        if (TypeID == ECS::InvalidComponentTypeID)
        {
            LOG_WARN_ONCE("[Net] A net message arrived that nothing here reads, or whose C# struct differs from the sender's, so it was dropped.");
            return;
        }

        const ECS::FComponentTypeInfo& Info = ECS::FComponentTypeRegistry::Get().GetInfo(TypeID);
        FEventScratch Scratch(Info);

        Reader.bFiniteOnly = Sender != 0;
        if (const CStruct* Struct = MessageStructOf(Info))
        {
            Struct->InitializeStruct(Scratch.Data);
            Struct->NetSerializeAll(Reader, Scratch.Data);
            if (!Reader.HasError())
            {
                static_cast<SNetMessage*>(Scratch.Data)->Sender = Sender;
                Events.Get(TypeID).Send(Scratch.Data);
            }
            Struct->DestroyStruct(Scratch.Data);
            return;
        }

        FScriptNetMessageLayout Layout;
        if (!MessageTypes().FindScript(TypeID, Layout))
        {
            return;
        }
        uint8* Raw = static_cast<uint8*>(Scratch.Data);
        Memory::Memzero(Raw, Info.Size);
        SerializeFields(Reader, Raw, Layout, Info.Size);
        if (Reader.HasError())
        {
            return;
        }
        WriteSender(Raw, Layout.SenderOffset, Info.Size, Sender);
        Events.Get(TypeID).Send(Raw);
    }

    void NetMessages::Deliver(ECS::FEventQueues& Events, ECS::FComponentTypeID TypeID, const void* Message, uint32 Sender)
    {
        using namespace NetMessagesInternal;

        const ECS::FComponentTypeInfo& Info = ECS::FComponentTypeRegistry::Get().GetInfo(TypeID);
        FEventScratch Scratch(Info);
        if (const CStruct* Struct = MessageStructOf(Info))
        {
            Struct->InitializeStruct(Scratch.Data);
            Struct->CopyStruct(Scratch.Data, Message);
            static_cast<SNetMessage*>(Scratch.Data)->Sender = Sender;
            Events.Get(TypeID).Send(Scratch.Data);
            Struct->DestroyStruct(Scratch.Data);
            return;
        }

        FScriptNetMessageLayout Layout;
        if (MessageTypes().FindScript(TypeID, Layout))
        {
            Memory::Memcpy(Scratch.Data, Message, Info.Size);
            WriteSender(static_cast<uint8*>(Scratch.Data), Layout.SenderOffset, Info.Size, Sender);
            Events.Get(TypeID).Send(Scratch.Data);
        }
    }
}
