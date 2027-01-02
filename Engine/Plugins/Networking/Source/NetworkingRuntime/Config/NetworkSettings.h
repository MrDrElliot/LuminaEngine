#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Config/DeveloperSettings.h"
#include "World/Net/NetInterpolation.h"
#include "NetworkSettings.generated.h"

namespace Lumina
{
    REFLECT(MinimalAPI, ConfigFile = "/Config/NetworkSettings.json", DisplayName = "Networking", Category = "Engine")
    class CNetworkSettings : public CDeveloperSettings
    {
        GENERATED_BODY()
    public:

        // Most remote connections a server accepts.
        PROPERTY(Editable, Category = "Server", ClampMin = 1, ClampMax = 50000)
        int32 MaxClients = 64;

        // How many sockets a server spreads its players over, each on a processor core of its own. Every 500 or so players need one. They take the ports from the game's own one up, which all have to be open.
        PROPERTY(Editable, Category = "Server", ClampMin = 1, ClampMax = 64)
        int32 ServerSockets = 1;

        // Most connections one address may hold, so one machine cannot take every slot. Players behind one router share an address. Zero is no limit.
        PROPERTY(Editable, Category = "Server", ClampMin = 0, ClampMax = 50000)
        int32 MaxClientsPerAddress = 64;

        // Bytes per second one client may send before the server kicks it, over ten seconds so a burst is fine. Zero is no limit.
        PROPERTY(Editable, Category = "Server", ClampMin = 0, Units = "B/s")
        int32 MaxBytesFromClient = 131072;

        // Seconds a client waits for its host to answer before it gives up and reports TimedOut.
        PROPERTY(Editable, Category = "Session", ClampMin = 1.0f, Units = "s")
        float ConnectTimeout = 10.0f;

        // Seconds a host gives a connected client to load the map and join before it drops the connection.
        PROPERTY(Editable, Category = "Session", ClampMin = 1.0f, Units = "s")
        float JoinTimeout = 60.0f;

        // The UDP port hosts answer local network session searches on. Every copy of the game on the network must agree on it.
        PROPERTY(Editable, Category = "Session", ClampMin = 1, ClampMax = 65535)
        int32 DiscoveryPort = 7776;

        // A dedicated server lists itself as a session once it is hosting, with no script having to create one.
        PROPERTY(Editable, Category = "Server")
        bool bListDedicatedServers = true;

        // What a dedicated server calls its session. Empty uses the project's name.
        PROPERTY(Editable, Category = "Server")
        FString ServerName;

        // Floor for how many seconds a simulated proxy renders behind the newest received server time.
        PROPERTY(Editable, Category = "Replication", ClampMin = 0.0f, ClampMax = 1.0f)
        float InterpDelay = SNetSmoothing().Delay;

        // Dead-reckons a proxy's position from its last velocity when render time runs past the newest sample.
        PROPERTY(Editable, Category = "Replication")
        bool bEnableExtrapolation = SNetSmoothing().bExtrapolate;

        // A proxy that moved farther than this between two updates snaps instead of interpolating, so a teleport stays a teleport.
        PROPERTY(Editable, Category = "Replication", ClampMin = 0.0f, Units = "m")
        float TeleportDistance = SNetSmoothing().TeleportDistance;

        // Most entities one client holds at once, keeping the nearest. Zero holds everything in range.
        PROPERTY(Editable, Category = "Replication", ClampMin = 0, ClampMax = 65535)
        int32 MaxRelevantPerClient = 0;

        // Bytes of movement and state per second one client may receive, less while its connection loses packets. Past it the stalest and nearest go first. Zero is unlimited.
        PROPERTY(Editable, Category = "Replication", ClampMin = 0, Units = "B/s")
        int32 MaxBytesPerClient = 131072;

        // Furthest back the host rewinds hitboxes to judge a shot. Longer forgives worse pings and lets players be hit later behind cover.
        PROPERTY(Editable, Category = "Lag Compensation", ClampMin = 0.0f, ClampMax = 1.0f, Units = "s")
        float MaxLagCompensationSeconds = 0.35f;

        // Hitbox snapshots a second, which shots interpolate between, so a fast host frame rate costs no extra memory. Zero records every frame.
        PROPERTY(Editable, Category = "Lag Compensation", ClampMin = 0.0f, ClampMax = 240.0f, Units = "Hz")
        float LagCompensationRecordRate = 60.0f;

        // How long a client keeps a predicted spawn's stand-in waiting for the host's copy before it decides the host refused.
        PROPERTY(Editable, Category = "Prediction", ClampMin = 0.1f, ClampMax = 10.0f, Units = "s")
        float PredictedSpawnTimeout = 1.0f;

        // How often each client receives snapshots, spread across server ticks. Zero sends every tick.
        PROPERTY(Editable, Category = "Replication", ClampMin = 0.0f, ClampMax = 240.0f, Units = "Hz")
        float ServerSendRate = 30.0f;

        // How often the host confirms a predicted character's state to its owner. Lower saves bandwidth and delays corrections.
        PROPERTY(Editable, Category = "Replication", ClampMin = 1.0f, ClampMax = 120.0f, Units = "Hz")
        float MoveAckRate = 20.0f;

        // Most seconds a proxy extrapolates past the newest sample before it holds still.
        PROPERTY(Editable, Category = "Replication", ClampMin = 0.0f, ClampMax = 1.0f)
        float MaxExtrapolation = SNetSmoothing().MaxExtrapolation;

        // Interpolation buffer depth per entity, in multiples of its measured send interval.
        PROPERTY(Editable, Category = "Replication", ClampMin = 1.0f, ClampMax = 3.0f)
        float InterpBufferIntervals = SNetSmoothing().BufferIntervals;

        // How long the host waits for a client to acknowledge a property packet before sending its entities again, when no later packet shows it lost.
        PROPERTY(Editable, Category = "Replication|Flow Control", ClampMin = 0.05f, ClampMax = 10.0f, Units = "s")
        float PropertyAckTimeout = 1.0f;

        SNetSmoothing GetSmoothing() const
        {
            SNetSmoothing Smoothing;
            Smoothing.Delay            = InterpDelay;
            Smoothing.BufferIntervals  = InterpBufferIntervals;
            Smoothing.TeleportDistance = TeleportDistance;
            Smoothing.bExtrapolate     = bEnableExtrapolation;
            Smoothing.MaxExtrapolation = MaxExtrapolation;
            return Smoothing;
        }
    };
}
