#pragma once

#include "Audio/Graph/AudioGraphTypes.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "AudioGraphPin.generated.h"

namespace Lumina
{
    REFLECT()
    class EDITOR_API CAudioGraphPin : public CEdNodeGraphPin
    {
        GENERATED_BODY()

    public:

        // The schema declares one pin type per value kind under the kind's own name.
        void SetPinType(EAudioGraphType InType) { PinType = InType; SetSchemaType(FName(ToString(InType))); }
        EAudioGraphType GetPinType() const { return PinType; }

    private:

        EAudioGraphType PinType = EAudioGraphType::Float;
    };
}
