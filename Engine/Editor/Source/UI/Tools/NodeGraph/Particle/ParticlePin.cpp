#include "ParticlePin.h"
#include "ParticleGraphNode.h"
#include "Core/Object/Cast.h"
#include <imgui.h>

namespace Lumina
{
    const void* FParticleInput::StaticPinKind()
    {
        static constexpr uint8 Tag = 0;
        return &Tag;
    }

    const void* FParticleOutput::StaticPinKind()
    {
        static constexpr uint8 Tag = 0;
        return &Tag;
    }

    FVector4& FParticleInput::GetDefault()
    {
        CParticleGraphNode* Node = Cast<CParticleGraphNode>(GetOwningNode());
        if (Node == nullptr)
        {
            return InitialDefault;
        }

        const auto& Inputs = Node->GetInputPins();
        int32 Slot = 0;
        while (Slot < Inputs.Num() && Inputs[Slot].Get() != this)
        {
            ++Slot;
        }

        // A saved value wins over the pin's initial one, and pins past the saved count start from theirs.
        for (int32 Missing = Node->PinDefaults.Num(); Missing <= Slot && Missing < Inputs.Num(); ++Missing)
        {
            const FParticleInput* Pin = PinCast<FParticleInput>(Inputs[Missing].Get());
            Node->PinDefaults.Add(Pin != nullptr ? Pin->InitialDefault : FVector4(0.0f));
        }
        return Slot < Node->PinDefaults.Num() ? Node->PinDefaults[Slot] : InitialDefault;
    }
}
