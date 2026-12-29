#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Threading/Sync.h"
#include "Networking/NetworkTypes.h"
#include "World/ECS/ComponentType.h"

namespace Lumina
{
    class FNetArchive;
    namespace ECS { class FEventQueues; }

    // Where a C# message keeps what cannot cross as it is, since it has no reflection to say.
    struct FScriptNetMessageLayout
    {
        uint32          WireId       = 0;
        uint32          SenderOffset = 0;
        TVector<uint32> EntityOffsets;
        TVector<uint32> NameOffsets;
    };

    // The event types that may cross the network, by the id each crosses under. Used by any thread that writes or reads one.
    class RUNTIME_API FNetMessageTypes
    {
    public:

        // Fields names every field and its type, which goes into the id, so a peer whose struct differs does not know the message rather than misreading it.
        void RegisterScript(ECS::FComponentTypeID TypeID, FScriptNetMessageLayout Layout, FStringView Fields);

        // A copy, so a reload registering again cannot change it under the caller.
        bool FindScript(ECS::FComponentTypeID TypeID, FScriptNetMessageLayout& OutLayout) const;

        // InvalidComponentTypeID for an id nothing here goes by.
        ECS::FComponentTypeID FindByWireId(uint32 WireId);

        // A C++ message leaves Fields empty, since FNetSchema already covers what it holds.
        static uint32 WireIdOf(const FName& Name, FStringView Fields = {});

    private:

        mutable FMutex                                             Lock;
        THashMap<ECS::FComponentTypeID, FScriptNetMessageLayout>   Scripts;
        THashMap<uint32, ECS::FComponentTypeID>                    ByWireId;
        int32                                                      NumTypesSeen = 0;
    };

    // Events that cross the network, for whichever netcode carries the bytes. An archive that translates entities translates the ones a message holds.
    namespace NetMessages
    {
        // False when the type neither derives from SNetMessage nor is a C# INetMessage.
        RUNTIME_API bool Write(FNetArchive& Writer, ECS::FComponentTypeID TypeID, const void* Message);

        // Raises an arrived message as its event. Anything that is not a message type is dropped.
        RUNTIME_API void Read(FNetArchive& Reader, ECS::FEventQueues& Events, uint32 Sender);

        // Raises Message here as if it had arrived from Sender.
        RUNTIME_API void Deliver(ECS::FEventQueues& Events, ECS::FComponentTypeID TypeID, const void* Message, uint32 Sender);

        // Whether a message the host sends is for the host as well.
        constexpr bool IsForHost(ENetMessageTarget Target, uint32 Connection)
        {
            return Target == ENetMessageTarget::Host || Target == ENetMessageTarget::Everyone || (Target == ENetMessageTarget::Client && Connection == 0);
        }
    }
}
