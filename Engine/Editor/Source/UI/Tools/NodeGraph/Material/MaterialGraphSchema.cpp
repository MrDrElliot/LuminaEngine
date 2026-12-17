#include "MaterialGraphSchema.h"

#include "MaterialInput.h"
#include "MaterialOutput.h"
#include "Core/Object/Cast.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "Containers/StringFormat.h"

namespace Lumina
{
    namespace
    {
        // Float for a non-material pin, the permissive answer that keeps unknown pins connecting freely.
        EMaterialInputType PinInputType(FEdNodeGraphPin* Pin)
        {
            if (FMaterialInput* In = PinCast<FMaterialInput>(Pin))
            {
                return In->GetInputType();
            }
            if (FMaterialOutput* Out = PinCast<FMaterialOutput>(Pin))
            {
                return Out->InputType;
            }
            return EMaterialInputType::Float;
        }

        bool IsRerouteEndpoint(FEdNodeGraphPin* Pin)
        {
            CEdGraphNode* Owner = Pin != nullptr ? Pin->GetOwningNode() : nullptr;
            return Owner != nullptr && Owner->IsUntypedPassthrough();
        }
    }

    bool FMaterialGraphSchema::CanCreateConnection(FEdNodeGraphPin* From, FEdNodeGraphPin* To, FString* OutReason) const
    {
        if (!FEdGraphSchema::CanCreateConnection(From, To, OutReason))
        {
            return false;
        }

        if (IsRerouteEndpoint(From) || IsRerouteEndpoint(To))
        {
            return true;
        }

        // Handles and surfaces only meet their own kind, while every float width converts into every other.
        auto Kind = [](EMaterialInputType Type)
        {
            return Type == EMaterialInputType::TextureHandle || Type == EMaterialInputType::Surface ? Type : EMaterialInputType::Float;
        };
        if (Kind(PinInputType(From)) == Kind(PinInputType(To)))
        {
            return true;
        }
        if (OutReason != nullptr)
        {
            *OutReason = Format("{} does not convert to {}.", From->GetPinTypeName(), To->GetPinTypeName());
        }
        return false;
    }

    const FMaterialGraphSchema& GetMaterialGraphSchema()
    {
        static FMaterialGraphSchema Schema;
        return Schema;
    }
}
