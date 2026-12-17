#include "MaterialReroute.h"

#include "MaterialInput.h"
#include "MaterialOutput.h"
#include "Core/Object/Class.h"
#include "MaterialNodeGraph.h"

namespace Lumina
{
    CClass* CMaterialReroute::GetSupportedGraphClass() const
    {
        return CMaterialNodeGraph::StaticClass();
    }

    TUniquePtr<FEdNodeGraphPin> CMaterialReroute::MakeInputPin() const
    {
        return MakeUnique<FMaterialInput>();
    }

    TUniquePtr<FEdNodeGraphPin> CMaterialReroute::MakeOutputPin() const
    {
        return MakeUnique<FMaterialOutput>();
    }
}
