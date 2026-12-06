#include "EditorPCH.h"
#include "AudioGraphFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CAudioGraphFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CAudioGraph>(Package, Name);
    }
}
