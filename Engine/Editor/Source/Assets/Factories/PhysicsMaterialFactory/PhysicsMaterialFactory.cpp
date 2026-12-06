#include "EditorPCH.h"
#include "PhysicsMaterialFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CPhysicsMaterialFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CPhysicsMaterial>(Package, Name);
    }
}
