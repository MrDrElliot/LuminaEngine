#include "FormulaNodes.h"

#include "Containers/StringFormat.h"
#include "Core/Object/Cast.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"

namespace Lumina
{
    void FFormulaEmitter::EmitInput(CEdNodeGraphPin* Input)
    {
        CEdGraphNode* Owner = Input->GetOwningNode();
        CFormulaNode* Source = Input->HasConnection() ? Cast<CFormulaNode>(Input->GetConnection(0)->GetOwningNode()) : nullptr;
        if (Source == nullptr)
        {
            // An unwired pin made from a member carries the value typed on it, and a wildcard has none to fall back on.
            if (const FProperty* Default = Input->GetDefaultProperty())
            {
                const bool bFlag = Default->GetType() == EPropertyTypeFlags::Bool;
                Steps.Add({ EFormulaOp::Push, bFlag ? (Input->ReadBoolDefault() ? 1.0f : 0.0f) : Input->ReadFloatDefault() });
                return;
            }
            Owner->AddError({ "Missing Input", Format("{} needs a value.", Input->GetPinName()), Owner });
            return;
        }

        // A node still being written that turns up again as its own input would never finish.
        if (Open.Contains(Source))
        {
            Owner->AddError({ "Loop", Format("{} is fed by its own result.", Input->GetPinName()), Owner });
            return;
        }

        Open.Add(Source);
        Source->Emit(*this);
        Open.Pop();
    }

    FString CFormulaNode_Number::GetNodeTitleText() const
    {
        return Format("{}", Value);
    }

    void CFormulaNode_Binary::Emit(FFormulaEmitter& Emitter)
    {
        Emitter.EmitInput(GetInputPins()[0].Get());
        Emitter.EmitInput(GetInputPins()[1].Get());
        Emitter.Steps.Add({ GetOp() });
    }

    FString CFormulaNode_Select::GetNodeSubtitle() const
    {
        const FString Type = GetOutputPins()[0]->GetPinTypeName();
        return Type.IsEmpty() ? FString("Takes the wired type") : Type;
    }

    void CFormulaNode_Select::Emit(FFormulaEmitter& Emitter)
    {
        for (const TStrongObjectPtr<CEdNodeGraphPin>& Input : GetInputPins())
        {
            Emitter.EmitInput(Input.Get());
        }
        Emitter.Steps.Add({ EFormulaOp::Select });

        const CEdNodeGraphPin* True  = GetInputPins()[1].Get();
        const CEdNodeGraphPin* False = GetInputPins()[2].Get();
        if (True->HasConnection() && False->HasConnection() && True->GetConnection(0) == False->GetConnection(0))
        {
            AddWarning({ "Same Choices", "If True and If False read the same value, so the condition changes nothing.", this });
        }
    }
}
