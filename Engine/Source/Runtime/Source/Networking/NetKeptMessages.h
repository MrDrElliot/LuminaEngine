#pragma once

#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "World/ECS/ComponentType.h"

namespace Lumina
{
    // A net message of any type, C++ or C#, held past the call that sent it.
    class RUNTIME_API FNetMessageCopy
    {
    public:

        FNetMessageCopy() = default;
        FNetMessageCopy(ECS::FComponentTypeID InTypeID, const void* Message);
        FNetMessageCopy(FNetMessageCopy&& Other) noexcept;
        FNetMessageCopy& operator=(FNetMessageCopy&& Other) noexcept;
        ~FNetMessageCopy();

        FNetMessageCopy(const FNetMessageCopy&) = delete;
        FNetMessageCopy& operator=(const FNetMessageCopy&) = delete;

        void* GetData() const { return Data; }

    private:

        ECS::FComponentTypeID TypeID = ECS::InvalidComponentTypeID;
        void*                 Data   = nullptr;
    };

    // What a host tells each client that joins, the newest message of every type and key. Main thread only.
    class RUNTIME_API FNetKeptMessages
    {
    public:

        FNetKeptMessages() = default;

        // The export would otherwise generate a copy that a move-only message cannot have.
        FNetKeptMessages(const FNetKeptMessages&) = delete;
        FNetKeptMessages& operator=(const FNetKeptMessages&) = delete;

        void Keep(ECS::FComponentTypeID TypeID, uint64 Key, const void* Message);

        // False when nothing was kept under it.
        bool Forget(ECS::FComponentTypeID TypeID, uint64 Key);
        void ForgetAll(ECS::FComponentTypeID TypeID);

        // In no particular order.
        void ForEach(TFunctionRef<void(ECS::FComponentTypeID, const void*)> Visit) const;

    private:

        THashMap<ECS::FComponentTypeID, THashMap<uint64, FNetMessageCopy>> ByType;
    };
}
