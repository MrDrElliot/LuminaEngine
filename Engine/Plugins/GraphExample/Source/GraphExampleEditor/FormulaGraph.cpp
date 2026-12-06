#include "FormulaGraph.h"

#include "Formula.h"
#include "FormulaNodes.h"
#include "Containers/StringFormat.h"
#include "Core/Object/Cast.h"

namespace Lumina
{
    CFormulaGraph::CFormulaGraph()
    {
        Schema.AddPinType({ FormulaPins::kNumber, IM_COL32(120, 200, 120, 255) });
        Schema.AddPinType({ FormulaPins::kFlag, IM_COL32(220, 90, 90, 255), EGraphPinShape::Diamond });

        // A flag reads as 0 or 1, while a number never becomes a flag without a Greater node.
        Schema.AddConversion(FormulaPins::kFlag, FormulaPins::kNumber);

        // A node declares its pins as members, and these say which pin type each member type becomes.
        Schema.MapValueType<float>(FormulaPins::kNumber);
        Schema.MapValueType<bool>(FormulaPins::kFlag);
    }

    void CFormulaGraph::Initialize()
    {
        Super::Initialize();

        if (FindResultNode() == nullptr)
        {
            CreateNode(CFormulaNode_Result::StaticClass());
        }
    }

    bool CFormulaGraph::IsGraphRootNode(CEdGraphNode* Node) const
    {
        return Cast<CFormulaNode_Result>(Node) != nullptr;
    }

    CFormulaNode_Result* CFormulaGraph::FindResultNode() const
    {
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            if (CFormulaNode_Result* Result = Cast<CFormulaNode_Result>(Node.Get()))
            {
                return Result;
            }
        }
        return nullptr;
    }

    bool CFormulaGraph::Compile(CFormula& Formula, FString& OutLog)
    {
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            Node->ClearDiagnostics();
        }

        FFormulaEmitter Emitter;
        if (CFormulaNode_Result* Result = FindResultNode())
        {
            Result->Emit(Emitter);
        }

        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            for (const EdNodeGraph::FError& Error : Node->GetErrors())
            {
                OutLog += Format("{} on {}. {}\n", Error.Name, Node->GetNodeDisplayName(), Error.Description);
            }
        }
        if (!OutLog.IsEmpty())
        {
            return false;
        }

        Formula.Steps = Move(Emitter.Steps);
        OutLog = Format("Result {}", Formula.Evaluate());
        return true;
    }
}
