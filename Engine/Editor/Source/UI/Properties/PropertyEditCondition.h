#pragma once

#include "Containers/Vector.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class FProperty;
}

namespace Lumina::PropertyTableInternal
{
    // EditCondition metadata, terms like "Prop", "Prop == V" or "Prop > V" combined with !, &&, || and parentheses, && binding tighter than ||.
    class FPropertyEditCondition
    {
    public:

        enum class EOperator : uint8
        {
            Truthy,
            Equals,
            NotEquals,
            Less,
            LessEqual,
            Greater,
            GreaterEqual,
        };

        struct FTerm
        {
            FProperty*  Property = nullptr;
            double      Expected = 0.0;
            EOperator   Operator = EOperator::Truthy;
            bool        bLiteralResolved = false;
        };

        enum class ENodeKind : uint8
        {
            Term,
            Not,
            And,
            Or,
        };

        struct FNode
        {
            ENodeKind Kind = ENodeKind::Term;
            int32     Left = -1;
            int32     Right = -1;
            FTerm     Term;
        };

        void Parse(FProperty* Source);
        bool Evaluate(void* ContainerPtr) const;
        bool IsBound() const { return Root >= 0; }
        bool ShouldHide() const { return bHides; }

    private:

        struct FParser;
        bool EvaluateNode(int32 Index, void* ContainerPtr) const;

        TVector<FNode>  Nodes;
        int32           Root = -1;
        bool            bHides = false;
    };
}
