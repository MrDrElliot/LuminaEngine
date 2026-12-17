#pragma once

#include "Audio/Graph/AudioGraphTypes.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"

namespace Lumina
{
    class EDITOR_API FAudioGraphPin : public FEdNodeGraphPin
    {
    public:

        static const void* StaticPinKind();
        const void* GetPinKind() const override { return StaticPinKind(); }


        // The schema declares one pin type per value kind under the kind's own name.
        void SetPinType(EAudioGraphType InType) { PinType = InType; SetSchemaType(FName(ToString(InType))); }
        EAudioGraphType GetPinType() const { return PinType; }

    private:

        EAudioGraphType PinType = EAudioGraphType::Float;
    };
}
