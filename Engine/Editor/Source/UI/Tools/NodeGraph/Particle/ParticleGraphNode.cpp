#include "ParticleGraphNode.h"

#include "ParticleNodeGraph.h"
#include "Core/Object/Cast.h"

namespace Lumina
{
    CClass* CParticleGraphNode::GetSupportedGraphClass() const
    {
        return CParticleNodeGraph::StaticClass();
    }

    FParticleInput* CParticleGraphNode::AddInput(const char* Name, EParticlePinType Type, const FVector4& Default)
    {
        FParticleInput* Pin = PinCast<FParticleInput>(CreatePin<FParticleInput>(Name, ENodePinDirection::Input));
        Pin->SetPinType(Type);
        Pin->SetDefaultFloat4(Default);
        return Pin;
    }

    FParticleOutput* CParticleGraphNode::AddOutput(const char* Name, EParticlePinType Type)
    {
        FParticleOutput* Pin = PinCast<FParticleOutput>(CreatePin<FParticleOutput>(Name, ENodePinDirection::Output));
        Pin->SetPinType(Type);
        return Pin;
    }
}
