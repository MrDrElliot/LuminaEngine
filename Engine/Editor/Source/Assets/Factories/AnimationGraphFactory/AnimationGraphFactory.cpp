#include "EditorPCH.h"
#include "AnimationGraphFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CAnimationGraphFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CAnimationGraph>(Package, Name);
    }
}
