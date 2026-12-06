#include "AnimGraphPin.h"
#include "imgui.h"

namespace Lumina
{
    void CAnimGraphPin::DrawPin()
    {
        if (InlineEditor && !HasConnection())
        {
            InlineEditor();
        }
    }

    FName GetAnimPinTypeName(EAnimPinType Type)
    {
        switch (Type)
        {
        case EAnimPinType::Pose:      return "Pose";
        case EAnimPinType::Value:     return "Value";
        case EAnimPinType::StateFlow: return "State Flow";
        default:                      return "Object";
        }
    }
}
