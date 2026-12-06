#include "Formula.h"

namespace Lumina
{
    float CFormula::Evaluate() const
    {
        TVector<float> Stack;
        const auto Pop = [&Stack]
        {
            const float Top = Stack.Last();
            Stack.Pop();
            return Top;
        };

        for (const SFormulaStep& Step : Steps)
        {
            if (Step.Op == EFormulaOp::Push)
            {
                Stack.Add(Step.Value);
                continue;
            }

            const float Right = Pop();
            const float Left  = Pop();
            switch (Step.Op)
            {
            case EFormulaOp::Add:      Stack.Add(Left + Right); break;
            case EFormulaOp::Multiply: Stack.Add(Left * Right); break;
            case EFormulaOp::Greater:  Stack.Add(Left > Right ? 1.0f : 0.0f); break;
            default:                   Stack.Add(Pop() != 0.0f ? Left : Right); break;
            }
        }

        return Stack.IsEmpty() ? 0.0f : Stack.Last();
    }
}
