#include "RuntimePCH.h"
#include "Networking/NetKeptMessages.h"

#include "Core/Math/Math.h"
#include "Core/Object/Class.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Memory/Memcpy.h"
#include "Memory/Memory.h"
#include "Networking/NetworkEvents.h"

namespace Lumina
{
    FNetMessageCopy::FNetMessageCopy(ECS::FComponentTypeID InTypeID, const void* Message)
        : TypeID(InTypeID)
    {
        const ECS::FComponentTypeInfo& Info = ECS::FComponentTypeRegistry::Get().GetInfo(TypeID);
        Data = Memory::Malloc(Math::Max(Info.Size, 1u), Math::Max(Info.Alignment, 1u));
        if (Info.CopyConstruct != nullptr)
        {
            Info.CopyConstruct(Info, Data, Message);
        }
        else
        {
            Memory::Memcpy(Data, Message, Info.Size);
        }
    }

    FNetMessageCopy::FNetMessageCopy(FNetMessageCopy&& Other) noexcept
        : TypeID(Other.TypeID)
        , Data(std::exchange(Other.Data, nullptr))
    {
    }

    FNetMessageCopy& FNetMessageCopy::operator=(FNetMessageCopy&& Other) noexcept
    {
        std::swap(TypeID, Other.TypeID);
        std::swap(Data, Other.Data);
        return *this;
    }

    FNetMessageCopy::~FNetMessageCopy()
    {
        if (Data == nullptr)
        {
            return;
        }
        const ECS::FComponentTypeInfo& Info = ECS::FComponentTypeRegistry::Get().GetInfo(TypeID);
        if (Info.Destruct != nullptr)
        {
            Info.Destruct(Info, Data);
        }
        Memory::Free(Data);
    }

    void FNetKeptMessages::Keep(ECS::FComponentTypeID TypeID, uint64 Key, const void* Message)
    {
        FNetMessageCopy Copy(TypeID, Message);
        const CStruct* Struct = ECS::FComponentTypeRegistry::Get().GetInfo(TypeID).GetStruct();
        if (Struct != nullptr && Struct->IsChildOf(SNetMessage::StaticStruct()))
        {
            static_cast<SNetMessage*>(Copy.GetData())->bKept = true;
        }
        TScopeLock Scope(Lock);
        ByType.FindOrAdd(TypeID).FindOrAdd(Key) = Move(Copy);
    }

    bool FNetKeptMessages::Forget(ECS::FComponentTypeID TypeID, uint64 Key)
    {
        TScopeLock Scope(Lock);
        THashMap<uint64, FNetMessageCopy>* Held = ByType.Find(TypeID);
        return Held != nullptr && Held->Remove(Key);
    }

    void FNetKeptMessages::ForgetAll(ECS::FComponentTypeID TypeID)
    {
        TScopeLock Scope(Lock);
        ByType.Remove(TypeID);
    }

    void FNetKeptMessages::ForEach(TFunctionRef<void(ECS::FComponentTypeID, const void*)> Visit) const
    {
        TScopeLock Scope(Lock);
        for (const auto& [TypeID, Held] : ByType)
        {
            for (const auto& [Key, Message] : Held)
            {
                Visit(TypeID, Message.GetData());
            }
        }
    }
}
