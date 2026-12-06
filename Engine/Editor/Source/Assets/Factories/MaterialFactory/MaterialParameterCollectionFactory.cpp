#include "EditorPCH.h"
#include "MaterialParameterCollectionFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CMaterialParameterCollectionFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CMaterialParameterCollection>(Package, Name);
    }
}
