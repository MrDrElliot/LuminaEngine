#pragma once

#include "Containers/Vector.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectMacros.h"
#include "Formula.generated.h"

namespace Lumina
{
    REFLECT()
    enum class EFormulaOp : uint8
    {
        Push,
        Add,
        Multiply,
        Greater,
        Select,
    };

    REFLECT()
    struct GRAPHEXAMPLERUNTIME_API SFormulaStep
    {
        GENERATED_BODY()

        PROPERTY()
        EFormulaOp Op = EFormulaOp::Push;

        // Push only.
        PROPERTY()
        float Value = 0.0f;
    };

    // A number worked out by a small stack program, which the editor module compiles from a node graph.
    REFLECT()
    class GRAPHEXAMPLERUNTIME_API CFormula : public CObject
    {
        GENERATED_BODY()

    public:

        bool IsAsset() const override { return true; }

        float Evaluate() const;

        // Written by the graph compiler, so a packaged game needs neither the graph nor the editor.
        PROPERTY(Hidden)
        TVector<SFormulaStep> Steps;
    };
}
