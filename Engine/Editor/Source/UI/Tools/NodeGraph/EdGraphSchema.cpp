#include "EdGraphSchema.h"
#include "EdGraphNode.h"
#include "EdNodeGraphPin.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Reflection/Type/LuminaTypes.h"

namespace Lumina
{
    const FGraphPinType* FEdGraphSchema::FindPinType(FName Name) const
    {
        auto Type = Algo::FindIf(PinTypes, [Name](const FGraphPinType& Candidate) { return Candidate.Name == Name; });
        return Type != PinTypes.end() ? &*Type : nullptr;
    }

    FName FEdGraphSchema::FindPinTypeForValue(const FProperty& Member) const
    {
        // Each module holds its own descriptor for a type, so two are compared by what they name.
        const FPropertyType& Wanted = *Member.GetDesc().Type;
        auto Mapped = Algo::FindIf(ValueTypes, [&Wanted](const TPair<const FPropertyType*, FName>& Entry)
        {
            const FPropertyType& Candidate = *Entry.Key;
            if (Candidate.Kind != Wanted.Kind)
            {
                return false;
            }
            switch (Wanted.Kind)
            {
            case EPropertyTypeFlags::Struct: return Candidate.GetStruct() == Wanted.GetStruct();
            case EPropertyTypeFlags::Object: return Candidate.GetClass() == Wanted.GetClass();
            case EPropertyTypeFlags::Enum:   return Candidate.GetEnum() == Wanted.GetEnum();
            default:                         return true;
            }
        });
        return Mapped != ValueTypes.end() ? Mapped->Value : FName();
    }

    bool FEdGraphSchema::CanCreateConnection(CEdNodeGraphPin* From, CEdNodeGraphPin* To, FString* OutReason) const
    {
        auto Refuse = [OutReason](FString Reason)
        {
            if (OutReason != nullptr)
            {
                *OutReason = Move(Reason);
            }
            return false;
        };

        if (From == nullptr || To == nullptr)
        {
            return Refuse("A connection needs both pins.");
        }

        if (From == To || From->GetOwningNode() == To->GetOwningNode())
        {
            return Refuse("A node cannot feed itself.");
        }

        if (From->IsExecutionPin() != To->IsExecutionPin())
        {
            return Refuse("An execution pin connects only to another execution pin.");
        }

        // An untyped pin, such as a reroute's, takes whatever the pin on its other side carries.
        const FName FromType = From->GetSchemaType();
        const FName ToType   = To->GetSchemaType();
        if (FromType.IsNone() || ToType.IsNone() || FromType == ToType || Conversions.Contains(TPair<FName, FName>(FromType, ToType)))
        {
            return true;
        }

        return Refuse(Format("{} does not convert to {}.", FromType, ToType));
    }

    bool FEdGraphSchema::AllowsMultipleConnections(CEdNodeGraphPin* InputPin) const
    {
        return false;
    }

    const FEdGraphSchema& GetDefaultEdGraphSchema()
    {
        static FEdGraphSchema DefaultSchema;
        return DefaultSchema;
    }
}
