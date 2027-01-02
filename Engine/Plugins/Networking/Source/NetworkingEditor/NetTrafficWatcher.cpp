#include "NetTrafficWatcher.h"

#include "World/ECS/Registry.h"

#include "Core/Object/ObjectHandleTyped.h"
#include "Net/NetForwardingTransport.h"
#include "Net/NetWorldState.h"
#include "NetTraffic.h"
#include "Platform/Time/PlatformTime.h"
#include "World/World.h"
#include "World/WorldContext.h"
#include "World/WorldManager.h"

namespace Lumina
{
    // Hands every packet to the recorder on its way to or from the real transport.
    class FNetTrafficTap final : public FNetForwardingTransport
    {
    public:

        FNetTrafficTap(FNetTrafficWatcher& InOwner, CWorld* InWorld, TUniquePtr<INetworkTransport> InInner)
            : FNetForwardingTransport(Move(InInner))
            , World(InWorld)
            , Owner(InOwner)
        {
            Owner.Taps.Add(this);
        }

        ~FNetTrafficTap() override { Owner.Taps.Remove(this); }

        void Service(TVector<FNetworkEvent>& OutEvents) override
        {
            const int32 First = OutEvents.Num();
            Inner->Service(OutEvents);
            Traffic.Advance(PlatformTime::Seconds());
            for (int32 Index = First; Index < OutEvents.Num(); ++Index)
            {
                const FNetworkEvent& Event = OutEvents[Index];
                if (Event.Type == ENetworkEventType::Data) { Record(Event.Connection, false, Event.Data.GetData(), static_cast<SIZE_T>(Event.Data.Num())); }
            }
        }

        bool Send(FConnectionHandle Connection, const void* Data, SIZE_T Size, uint8 Channel, ESendMode Mode) override
        {
            Record(Connection, true, Data, Size);
            return Inner->Send(Connection, Data, Size, Channel, Mode);
        }

        void SendAll(TSpan<const FNetPacket> Packets) override
        {
            for (const FNetPacket& Packet : Packets) { Record(Packet.Connection, true, Packet.Data, Packet.Size); }
            Inner->SendAll(Packets);
        }

        FNetTraffic Traffic;

        // Whose entities the packets are about. A change of map hands this on to the next one.
        TWeakObjectPtr<CWorld> World;

    private:

        void Record(FConnectionHandle Connection, bool bSent, const void* Data, SIZE_T Size)
        {
            CWorld* const Live = World.Get();
            if (FNetWorldState* State = Live != nullptr ? Live->TryGetSingleton<FNetWorldState>() : nullptr)
            {
                Traffic.Record(Live->GetEntityRegistry(), *State, Connection.Value, bSent, Data, Size);
            }
        }

        FNetTrafficWatcher& Owner;
    };

    FNetWorldState* FNetTrafficWatcher::NetStateOf(CWorld* World)
    {
        FNetWorldState* State = World != nullptr ? World->TryGetSingleton<FNetWorldState>() : nullptr;
        return State != nullptr && State->Transport != nullptr ? State : nullptr;
    }

    FNetTraffic* FNetTrafficWatcher::Watch(CWorld* World)
    {
        FNetWorldState* State = NetStateOf(World);
        if (State == nullptr)
        {
            return nullptr;
        }
        const int32 Known = Taps.IndexOfByPredicate([&](const FNetTrafficTap* Tap) { return Tap == State->Transport.get(); });
        if (Known == Constants::kIndexNone)
        {
            State->Transport = MakeUnique<FNetTrafficTap>(*this, World, Move(State->Transport));
        }
        FNetTrafficTap* const Tap = Known != Constants::kIndexNone ? Taps[Known] : Taps.Last();
        Tap->World = World;
        return &Tap->Traffic;
    }

    void FNetTrafficWatcher::StopAll()
    {
        if (Taps.IsEmpty())
        {
            return;
        }
        Global::GWorldManager->ForEachWorld([&](CWorld& World)
        {
            FNetWorldState* State = NetStateOf(&World);
            const int32 Known = State != nullptr ? Taps.IndexOfByPredicate([&](const FNetTrafficTap* Tap) { return Tap == State->Transport.get(); }) : Constants::kIndexNone;
            if (Known != Constants::kIndexNone)
            {
                State->Transport = Taps[Known]->TakeInner();
            }
        });
    }
}
