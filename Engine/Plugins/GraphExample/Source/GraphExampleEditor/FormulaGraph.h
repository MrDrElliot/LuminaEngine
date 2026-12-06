#pragma once

#include "UI/Tools/NodeGraph/EdGraphSchema.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include "FormulaGraph.generated.h"

namespace Lumina
{
    class CFormula;
    class CFormulaNode_Result;

    namespace FormulaPins
    {
        inline constexpr const char* kNumber = "Number";
        inline constexpr const char* kFlag   = "Flag";
    }

    // The canvas a Formula is edited on. Its nodes are every CFormulaNode subclass, found through reflection.
    REFLECT()
    class GRAPHEXAMPLEEDITOR_API CFormulaGraph : public CEdNodeGraph
    {
        GENERATED_BODY()

    public:

        CFormulaGraph();

        void Initialize() override;

        const FEdGraphSchema& GetSchema() const override { return Schema; }
        bool ShouldDrawInlinePinEditors() const override { return true; }

        // Arrange lays the graph out from this node, and the canvas fades whatever does not lead to it.
        bool IsGraphRootNode(CEdGraphNode* Node) const override;

        // Writes the program that works out the Result node's input, leaving each problem on the node that has it.
        bool Compile(CFormula& Formula, FString& OutLog);

    private:

        CFormulaNode_Result* FindResultNode() const;

        // Owned by the graph, so the pin types need no global to live in.
        FEdGraphSchema Schema;
    };
}
