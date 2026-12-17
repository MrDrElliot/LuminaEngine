#include "EditorPCH.h"
#include "StateTreeFactory.h"


namespace Lumina
{
    TStrongObjectPtr<CObject> CStateTreeFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        // Starts with one state, since a tree with none does not compile.
        TStrongObjectPtr<CStateTree> Tree = NewObject<CStateTree>(Package, Name);
        Tree->States.AddDefaultedGetRef().Name = FName("Root");
        Tree->Compile();
        return Tree;
    }
}
