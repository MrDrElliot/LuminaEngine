#pragma once

#include "Formula.h"
#include "FormulaGraph.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "FormulaNodes.generated.h"

namespace Lumina
{
    class CFormulaNode;

    // Walks back from the Result node, writing the steps for a node's inputs ahead of the step that uses them.
    struct FFormulaEmitter
    {
        void EmitInput(CEdNodeGraphPin* Input);

        TVector<SFormulaStep>  Steps;
        TVector<CFormulaNode*> Open;
    };

    // Every formula node derives from this, and answering with the graph class is all it takes to be offered there.
    REFLECT(NotPlaceable)
    class GRAPHEXAMPLEEDITOR_API CFormulaNode : public CEdGraphNode
    {
        GENERATED_BODY()

    public:

        CClass* GetSupportedGraphClass() const override { return CFormulaGraph::StaticClass(); }
        FFixedString GetNodeCategory() const override { return "Formula"; }

        // Leaves this node's value on the stack.
        virtual void Emit(FFormulaEmitter& Emitter) {}
    };

    REFLECT()
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Number : public CFormulaNode
    {
        GENERATED_BODY()

    public:

        void Emit(FFormulaEmitter& Emitter) override { Emitter.Steps.Add({ EFormulaOp::Push, Value }); }

        FStringView GetNodeDisplayName() const override { return "Number"; }
        FStringView GetNodeTooltip() const override { return "A number typed into the details panel."; }
        FString GetNodeTitleText() const override;

        PROPERTY(Editable)
        float Value = 1.0f;

        PROPERTY(Pin = Output)
        float Out = 0.0f;
    };

    // Two numbers in, each typed on its pin while nothing is wired to it, with the subclass naming the step that joins them.
    REFLECT(NotPlaceable)
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Binary : public CFormulaNode
    {
        GENERATED_BODY()

    public:

        void Emit(FFormulaEmitter& Emitter) override;

        virtual EFormulaOp GetOp() const { return EFormulaOp::Add; }

        PROPERTY(Pin = Input)
        float A = 0.0f;

        PROPERTY(Pin = Input)
        float B = 0.0f;
    };

    REFLECT()
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Add : public CFormulaNode_Binary
    {
        GENERATED_BODY()

    public:

        FStringView GetNodeDisplayName() const override { return "Add"; }
        FStringView GetNodeTooltip() const override { return "A plus B."; }

        PROPERTY(Pin = Output)
        float Result = 0.0f;
    };

    REFLECT()
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Multiply : public CFormulaNode_Binary
    {
        GENERATED_BODY()

    public:

        FStringView GetNodeDisplayName() const override { return "Multiply"; }
        FStringView GetNodeTooltip() const override { return "A times B."; }
        EFormulaOp GetOp() const override { return EFormulaOp::Multiply; }

        PROPERTY(Pin = Output)
        float Result = 0.0f;
    };

    REFLECT()
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Greater : public CFormulaNode_Binary
    {
        GENERATED_BODY()

    public:

        FStringView GetNodeDisplayName() const override { return "Greater"; }
        FStringView GetNodeTooltip() const override { return "Set when A is above B."; }
        EFormulaOp GetOp() const override { return EFormulaOp::Greater; }

        // A bool member is a Flag pin, because the graph's schema maps the one onto the other.
        PROPERTY(Pin = Output)
        bool Result = false;
    };

    REFLECT()
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Select : public CFormulaNode
    {
        GENERATED_BODY()

    public:

        void Emit(FFormulaEmitter& Emitter) override;

        FStringView GetNodeDisplayName() const override { return "Select"; }
        FStringView GetNodeTooltip() const override { return "One of two values, picked by a flag."; }

        // Names the type the wildcard pins settled on, and the header grows a line to show it.
        FString GetNodeSubtitle() const override;

        // Picks If True when set and If False when clear.
        PROPERTY(Pin = Input)
        bool Condition = false;

        // The wildcard pins take the type of whatever is wired to any of them, so one node selects numbers or flags.
        PROPERTY(Pin = Input)
        SGraphWildcard IfTrue;

        PROPERTY(Pin = Input)
        SGraphWildcard IfFalse;

        PROPERTY(Pin = Output)
        SGraphWildcard Result;
    };

    // The graph makes one of these itself and compiles from it, so it is neither offered nor deletable.
    REFLECT(NotPlaceable)
    class GRAPHEXAMPLEEDITOR_API CFormulaNode_Result : public CFormulaNode
    {
        GENERATED_BODY()

    public:

        void Emit(FFormulaEmitter& Emitter) override { Emitter.EmitInput(GetInputPins()[0].Get()); }

        FStringView GetNodeDisplayName() const override { return "Result"; }
        uint32 GetNodeTitleColor() const override { return IM_COL32(38, 92, 130, 255); }
        bool IsDeletable() const override { return false; }

        // What the formula evaluates to.
        PROPERTY(Pin = Input)
        float Value = 0.0f;
    };
}
