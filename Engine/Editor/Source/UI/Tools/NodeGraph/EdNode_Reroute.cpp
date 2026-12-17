#include "EdNode_Reroute.h"

#include "EdNodeGraphPin.h"
#include "Core/Object/Class.h"

namespace Lumina
{
    void CEdNode_Reroute::BuildNode()
    {
        Output = AddPin(MakeOutputPin(), "", ENodePinDirection::Output);
        Output->SetShouldDrawEditor(false);

        Input = AddPin(MakeInputPin(), "", ENodePinDirection::Input);
        Input->SetShouldDrawEditor(false);
    }

    TUniquePtr<FEdNodeGraphPin> CEdNode_Reroute::MakeInputPin() const
    {
        return MakeUnique<FEdNodeGraphPin>();
    }

    TUniquePtr<FEdNodeGraphPin> CEdNode_Reroute::MakeOutputPin() const
    {
        return MakeUnique<FEdNodeGraphPin>();
    }
}
