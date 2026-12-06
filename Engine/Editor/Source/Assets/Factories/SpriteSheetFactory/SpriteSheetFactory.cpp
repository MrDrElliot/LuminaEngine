#include "SpriteSheetFactory.h"

namespace Lumina
{
    TStrongObjectPtr<CObject> CSpriteSheetFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        return NewObject<CSpriteSheet>(Package, Name);
    }
}
