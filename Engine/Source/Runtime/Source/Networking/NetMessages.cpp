#include "RuntimePCH.h"
#include "Networking/NetMessages.h"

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

        void TranslateEntities(uint8* Bytes, const FScriptNetMessageLayout& Layout, uint32 Size, const TFunction<uint32(uint32)>& Translate)
        {
            if (!Translate)
            {
                return;
            }
            for (uint32 Offset : Layout.EntityOffsets)
            {
                if (Offset + sizeof(uint32) <= Size)
                {
                    uint32 Id = 0;
                    Memory::Memcpy(&Id, Bytes + Offset, sizeof(uint32));
                    Id = Translate(Id);
                    Memory::Memcpy(Bytes + Offset, &Id, sizeof(uint32));
                }
            }
        }

        // Follow the struct's own bytes, where a name is only a number this process gave it.
        void SerializeNames(FNetArchive& Ar, uint8* Bytes, const FScriptNetMessageLayout& Layout, uint32 Size)
        {
            for (uint32 Offset : Layout.NameOffsets)
            {
                if (Offset + sizeof(FName) <= Size)
                {
                    FName Name;
                    if (Ar.IsWriting())
                    {
                        Memory::Memcpy(&Name, Bytes + Offset, sizeof(FName));
                    }
                    Ar.SerializeName(Name);
                    Memory::Memcpy(Bytes + Offset, &Name, sizeof(FName));
                }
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
            TVector<uint8> Bytes;
            Bytes.Append(static_cast<const uint8*>(Message), static_cast<int32>(Info.Size));
            TranslateEntities(Bytes.GetData(), Layout, Info.Size, Writer.EntityToNetGUID);
            Writer.Serialize(Bytes.GetData(), Info.Size);
            SerializeNames(Writer, Bytes.GetData(), Layout, Info.Size);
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
        Reader.Serialize(Raw, Info.Size);
        SerializeNames(Reader, Raw, Layout, Info.Size);
        if (Reader.HasError())
        {
            return;
        }
        TranslateEntities(Raw, Layout, Info.Size, Reader.NetGUIDToEntity);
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
