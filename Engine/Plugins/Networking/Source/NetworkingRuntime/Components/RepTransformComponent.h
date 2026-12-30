#pragma once

#include "Core/Serialization/NetQuantize.h"

namespace Lumina
{
    // The FNetRecords update that last saw the quantized pose or scale change, so each client can compare against what it was last sent.
    struct FNetChangeSeq
    {
        uint32 Pose  = 0;
        uint32 Scale = 0;

        bool operator==(const FNetChangeSeq&) const = default;
    };

    // What a client last sent the host of an entity it owns. The poses it receives live in FNetInterpolation.
    struct FNetUploadedPose
    {
        //~ Quantized, so an integer compare tells whether it moved.
        NetQuantize::FQuantizedVector LastSentPos;
        NetQuantize::FQuantizedQuat   LastSentRot;
        NetQuantize::FQuantizedVector LastSentScale;
        bool  bSendCacheValid   = false;
        float TimeSinceLastSend = 0.0f;

        // How often the pose it came to rest in has been repeated, since nobody confirms those.
        uint8 RestRepeats       = 0;
    };

    // On a client, a proxy whose body has yet to be handed to the network.
    struct FNetUnfrozenProxy {};
}
