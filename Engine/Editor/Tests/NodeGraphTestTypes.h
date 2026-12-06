#pragma once

#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "UI/Tools/NodeGraph/EdGraphSchema.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"

#include "NodeGraphTestTypes.generated.h"

namespace Lumina
{
    // A node whose title and input were both renamed after graphs using it were saved.
    REFLECT(NoCSharp)
    class CRenamedPinTestNode : public CEdGraphNode
    {
        GENERATED_BODY()

    public:

        void BuildNode() override { CreatePin(CEdNodeGraphPin::StaticClass(), "Level", ENodePinDirection::Input); }
        FStringView GetNodeDisplayName() const override { return "Gain"; }
        void GetPinRenames(TVector<FGraphPinRename>& OutRenames) const override { OutRenames.Add({ "Volume", "Level" }); }
        void GetFormerDisplayNames(TVector<FStringView>& OutNames) const override { OutNames.Add("Node"); }
    };

    // A node whose pins are its tagged members, plus one built by hand that a rebuild can take away.
    REFLECT(NoCSharp)
    class CMemberPinTestNode : public CEdGraphNode
    {
        GENERATED_BODY()

    public:

        void BuildNode() override
        {
            BuildMemberPins();
            if (bExtra)
            {
                CreateTypedPin("Extra", ENodePinDirection::Input, "Number");
            }
        }

        // Scales the level.
        PROPERTY(Pin = Input)
        float Gain = 1.0f;

        PROPERTY(Pin = Input)
        SGraphWildcard Any;

        PROPERTY(Pin = Output)
        float Level = 0.0f;

        bool bExtra = true;
    };

    // A graph that declares its pin types the way a plugin's would.
    REFLECT(NoCSharp)
    class CTypedTestGraph : public CEdNodeGraph
    {
        GENERATED_BODY()

    public:

        CTypedTestGraph()
        {
            Schema.AddPinType({ "Number", IM_COL32(120, 200, 120, 255) });
            Schema.AddPinType({ "Text", IM_COL32(220, 120, 200, 255), EGraphPinShape::Square });
            Schema.AddPinType({ "Pulse", IM_COL32_WHITE, EGraphPinShape::Circle, true });
            Schema.AddConversion("Number", "Text");
            Schema.MapValueType<float>("Number");
        }

        const FEdGraphSchema& GetSchema() const override { return Schema; }

    private:

        FEdGraphSchema Schema;
    };
}
