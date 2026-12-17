#include "AnimGraphPin.h"
#include "imgui.h"

namespace Lumina
{
    const void* FAnimGraphPin::StaticPinKind()
    {
        static constexpr uint8 Tag = 0;
        return &Tag;
    }

    void FAnimGraphPin::DrawPin()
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
