#include "AnimGraphSchema.h"
#include "AnimGraphPin.h"
#include "Core/Object/Cast.h"

namespace Lumina
{
    FAnimGraphSchema::FAnimGraphSchema()
    {
        AddPinType({ GetAnimPinTypeName(EAnimPinType::Pose),      IM_COL32(120, 220, 130, 255) });
        AddPinType({ GetAnimPinTypeName(EAnimPinType::Value),     IM_COL32(110, 170, 240, 255) });
        AddPinType({ GetAnimPinTypeName(EAnimPinType::StateFlow), IM_COL32(240, 200, 100, 255) });
        AddPinType({ GetAnimPinTypeName(EAnimPinType::Object),    IM_COL32(210, 130, 235, 255) });
    }

    bool FAnimGraphSchema::AllowsMultipleConnections(FEdNodeGraphPin* InputPin) const
    {
        FAnimGraphPin* AnimPin = PinCast<FAnimGraphPin>(InputPin);
        return AnimPin != nullptr && AnimPin->bAllowMultipleConnections;
    }

    const FAnimGraphSchema& GetAnimGraphSchema()
    {
        static FAnimGraphSchema Schema;
        return Schema;
    }
}
