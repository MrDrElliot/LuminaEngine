#pragma once

#include "GraphEditor.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Reflection/PropertyTypeTraits.h"

namespace Lumina
{
    class CEdNodeGraphPin;
    class CEdGraphNode;
    class FProperty;
}

namespace Lumina
{
    // A kind of value a pin carries, declared once on the schema so every pin naming it looks and connects alike.
    struct FGraphPinType
    {
        FName          Name;
        ImU32          Color      = IM_COL32_WHITE;
        EGraphPinShape Shape      = EGraphPinShape::Circle;
        bool           bExecution = false;
    };

    // Per-graph connection rules that derived graphs customize by returning a subclass from CEdNodeGraph::GetSchema.
    struct EDITOR_API FEdGraphSchema
    {
        virtual ~FEdGraphSchema() = default;

        void AddPinType(const FGraphPinType& Type) { PinTypes.Add(Type); }

        // Lets an output of From feed an input of To with no converter node between them.
        void AddConversion(FName From, FName To) { Conversions.Emplace(From, To); }

        const FGraphPinType* FindPinType(FName Name) const;

        // A node member of C++ type T that is tagged as a pin becomes a pin of PinType.
        template<typename T>
        void MapValueType(FName PinType) { ValueTypes.Emplace(PropertyTypeOf<T>, PinType); }

        // None when the schema maps nothing to the member's type, which leaves the pin untyped.
        FName FindPinTypeForValue(const FProperty& Member) const;

        // OutReason, when given, is filled with why a refused pair was refused.
        virtual bool CanCreateConnection(CEdNodeGraphPin* From, CEdNodeGraphPin* To, FString* OutReason = nullptr) const;

        virtual bool AllowsMultipleConnections(CEdNodeGraphPin* InputPin) const;

    private:

        TVector<FGraphPinType>       PinTypes;
        TVector<TPair<FName, FName>> Conversions;
        TVector<TPair<const FPropertyType*, FName>> ValueTypes;
    };

    // Default schema used by CEdNodeGraph when no derived schema is supplied.
    EDITOR_API const FEdGraphSchema& GetDefaultEdGraphSchema();
}
