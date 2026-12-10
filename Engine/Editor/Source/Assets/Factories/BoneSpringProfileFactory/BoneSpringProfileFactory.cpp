#include "EditorPCH.h"
#include "BoneSpringProfileFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CBoneSpringProfileFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CBoneSpringProfile>(Package, Name);
    }
}
