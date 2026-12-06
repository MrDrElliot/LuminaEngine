#include "EditorPCH.h"
#include "WorldFactory.h"

#include "Scene/DefaultScene.h"


namespace Lumina
{
    TStrongObjectPtr<CObject> CWorldFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        TStrongObjectPtr<CWorld> World = NewObject<CWorld>(Package, Name);

        DefaultScene::PopulateStarterLevel(World.Get());

        return World;
    }
}
