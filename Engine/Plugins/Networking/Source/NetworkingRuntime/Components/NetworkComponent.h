#pragma once
#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Math.h"
#include "Physics/PhysicsTypes.h"
#include "World/Net/NetGUID.h"
#include "NetworkComponent.generated.h"

namespace Lumina
{
    // Per-peer authority role for a networked entity.
    REFLECT()
    enum class ENetRole : uint8
    {
        None,            // not yet resolved
        SimulatedProxy,  // remote-owned; state arrives from the authority (interpolated)
        AutonomousProxy, // locally-controlled proxy of an authority entity
        Authority,       // this peer owns the truth (the server)
    };

    // Marks an entity for networking. Runtime net state is derived per peer by CNetworkSystem and never saved.
    REFLECT(Component, Category = "Networking")
    struct NETWORKINGRUNTIME_API SNetworkComponent
    {
        GENERATED_BODY()

        /** When false the entity has a stable identity but is not replicated. */
        PROPERTY(Editable, Category = "Networking")
        bool bReplicates = true;

        /** Sent to every client however far away it is. */
        PROPERTY(Editable, Category = "Networking")
        bool bAlwaysRelevant = false;

        /** Only its owning client knows it is there, such as what a player carries. */
        PROPERTY(Editable, Category = "Networking")
        bool bOnlyForOwner = false;

        /** The layers it is on, one per bit. A client sees it when CNetSubsystem::SetVisibleLayers left it one of them, and its owner always does. */
        PROPERTY(Editable, Category = "Networking")
        uint32 VisibilityLayers = 1;

        /** When false the entity exists only on the server; clients strip it at world load. */
        PROPERTY(Editable, Category = "Networking")
        bool bNetLoadOnClient = true;

        /** Replicate this entity's transform. The server only sends it on frames where it actually moved. */
        PROPERTY(Editable, Category = "Networking")
        bool bReplicatesMovement = true;

        /** Its owner says where it is and the host believes it, so a cheater could put it anywhere. A character is moved by its owner's input without this. */
        PROPERTY(Editable, Sync, Category = "Networking")
        bool bOwnerMoves = false;

        // Destroyed when its owning connection leaves, rather than handed back to the host.
        PROPERTY(Editable, Category = "Networking")
        bool bDestroyWithOwner = false;

        /** The most times a second this entity's movement is sent, by the host and by a client that owns it. Clients
         *  smooth over the time between, so a crowd at 15 looks as it does at 30. <= 0 sends as often as the server does. */
        PROPERTY(Editable, Sync, Category = "Networking")
        float NetUpdateFrequency = 60.0f;

        //~ Runtime net state (derived per-peer; not serialized). Read-only debug visibility.

        /** Stable network identity, resolved per peer. */
        PROPERTY(ReadOnly, NoSerialize, Category = "Networking|Debug")
        SNetGUID NetGUID;

        /** This peer's role. Authority on the server, proxy on clients. */
        PROPERTY(ReadOnly, NoSerialize, Category = "Networking|Debug")
        ENetRole LocalRole = ENetRole::None;

        /** The far end's role (Authority as seen from a client; the proxy role as seen from the server). */
        PROPERTY(ReadOnly, NoSerialize, Category = "Networking|Debug")
        ENetRole RemoteRole = ENetRole::None;

        /** Owning connection (FConnectionHandle::Value); 0 = server-owned / unowned. */
        PROPERTY(ReadOnly, NoSerialize, Category = "Networking|Debug")
        uint32 OwningConnectionId = 0;

        // The client that predicted this spawn and the key it sent, so that client pairs the host's copy with its stand-in.
        PROPERTY(ReadOnly, Sync, Category = "Networking|Debug")
        uint32 PredictedBy = 0;

        PROPERTY(ReadOnly, Sync, Category = "Networking|Debug")
        uint32 PredictionKey = 0;

        // Copied from the parent at runtime, so a hierarchy replicates as one unit without a component on every child.
        PROPERTY(ReadOnly, NoSerialize, Category = "Networking|Debug")
        bool bInherited = false;

        // Client-only latch set once a proxy's body is Kinematic, so the local sim stops fighting replicated transforms.
        bool bProxyPhysicsConfigured = false;

        // What the body was before the proxy froze it, which tearing the entity off gives back. Unset when nothing was frozen.
        TOptional<EBodyType> AuthoredBodyType;
    };
}
