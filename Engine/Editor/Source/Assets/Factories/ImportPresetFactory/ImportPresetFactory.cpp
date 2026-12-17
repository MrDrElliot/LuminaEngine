#include "EditorPCH.h"
#include "ImportPresetFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CImportPresetFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CImportPreset>(Package, Name);
    }
}
