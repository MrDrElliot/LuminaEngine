#include "EditorPCH.h"
#include "AudioGraphSchema.h"

#include "Audio/Graph/AudioGraphTypes.h"

namespace Lumina
{
    FAudioGraphSchema::FAudioGraphSchema()
    {
        auto Declare = [this](EAudioGraphType Type, ImU32 Color)
        {
            AddPinType({ FName(ToString(Type)), Color, EGraphPinShape::Circle, Type == EAudioGraphType::Trigger });
        };
        Declare(EAudioGraphType::Audio,   IM_COL32(120, 200, 255, 255));
        Declare(EAudioGraphType::Float,   IM_COL32(160, 230, 130, 255));
        Declare(EAudioGraphType::Int32,   IM_COL32(120, 200, 190, 255));
        Declare(EAudioGraphType::Bool,    IM_COL32(220, 110, 110, 255));
        Declare(EAudioGraphType::Trigger, IM_COL32(255, 200, 90, 255));
        Declare(EAudioGraphType::Wave,    IM_COL32(210, 140, 240, 255));
    }

    const FAudioGraphSchema& GetAudioGraphSchema()
    {
        static FAudioGraphSchema Schema;
        return Schema;
    }
}
