#include "EditorPCH.h"
#include "SoundAttenuationFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CSoundAttenuationFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CSoundAttenuation>(Package, Name);
    }
}
