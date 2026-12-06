#include "EditorPCH.h"
#include "AudioNodes_Generators.h"

#include "UI/Tools/NodeGraph/Audio/AudioGraphPin.h"

namespace Lumina
{
    void CAudioNode_RandomWave::GetNodeWaves(TVector<CAudioStream*>& OutWaves) const
    {
        for (const TStrongObjectPtr<CAudioStream>& Wave : Waves)
        {
            OutWaves.Add(Wave.Get());
        }
    }
}
