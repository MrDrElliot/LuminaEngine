#pragma once

#include "Core/Serialization/NetQuantize.h"

namespace Lumina
{
    // Bumped each time the quantized pose or scale changes, so each client can compare against what it was last sent.
    struct FNetChangeSeq
    {
        uint32 Pose  = 0;
        uint32 Scale = 0;
    };

    // What this peer last sent of an entity's transform. The poses it receives live in FNetInterpolation.
    struct FRepTransform
    {
        // Mirror of SNetworkComponent::NetGUID, set on add.
        uint32 NetGUID = 0;

        //~ Quantized last-sent pose, where an integer compare drives change detection and the send reuses it verbatim.
        NetQuantize::FQuantizedVector LastSentPos;
        NetQuantize::FQuantizedQuat   LastSentRot;
        NetQuantize::FQuantizedVector LastSentScale;
        bool  bSendCacheValid   = false;
        float TimeSinceLastSend = 0.0f;

        // A character's view pitch as last sent, in the same steps the wire carries.
        int8  LastSentPitch     = 0;

        // A character's FNetCharacterMoveState as last sent.
        uint8 LastSentMoveState = 0;

        FNetChangeSeq ChangeSeq;
    };
}
