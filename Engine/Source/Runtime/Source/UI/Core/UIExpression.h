#pragma once

#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    enum class EUIData : uint8 { None, Bool, Int, Number, Text };

    // One value on its way between a data model and a page.
    struct RUNTIME_API FUIData
    {
        FUIData() = default;
        explicit FUIData(bool Value) : Type(EUIData::Bool), Int(Value ? 1 : 0) {}
        explicit FUIData(int32 Value) : Type(EUIData::Int), Int(Value) {}
        explicit FUIData(int64 Value) : Type(EUIData::Int), Int(Value) {}
        explicit FUIData(double Value) : Type(EUIData::Number), Number(Value) {}
        explicit FUIData(FString Value) : Type(EUIData::Text), Text(Move(Value)) {}
        explicit FUIData(FStringView Value) : Type(EUIData::Text), Text(Value) {}
        explicit FUIData(const char* Value) : FUIData(FStringView(Value)) {}

        NODISCARD bool IsText() const { return Type == EUIData::Text; }
        // Whether text can be read as a number too.
        NODISCARD bool IsNumber() const;
        // Text counts as true unless it is empty, 0 or false.
        NODISCARD bool AsBool() const;
        NODISCARD double AsNumber() const;
        NODISCARD int64 AsInt() const;
        NODISCARD FString AsText() const;
        void AppendTo(FString& Out) const;
        // Compares as text as soon as either side is text.
        NODISCARD bool Matches(const FUIData& Other) const;
        NODISCARD bool operator==(const FUIData& Other) const;

        EUIData Type = EUIData::None;
        union
        {
            int64  Int = 0;
            double Number;
        };
        FString Text;
    };

    // One step of a path such as Player.Items[2].Name, either a member or a place in a list.
    struct FUIPathStep
    {
        // The index is worked out while the expression runs.
        static constexpr int32 kComputed = -2;

        FName Member;
        int32 Index = -1;
        // The row that the index is of, for rows that can change places, and zero for all others.
        uint32 Row = 0;
    };

    // Compiled text, value or commands of a page, shared by everything written the same way.
    class FUIExpression
    {
    public:

        enum class EForm : uint8
        {
            // Health / MaxHealth * 100
            Value,
            // Health is {{ Health }} of {{ MaxHealth }}
            Text,
            // Buy(Item.Id); Open = false
            Commands,
        };

        struct FReference
        {
            FName                   Root;
            TVector<FUIPathStep, 2> Steps;
        };

        // Where an expression reads its variables from, by their position in GetReferences.
        class IScope
        {
        public:
            virtual void Read(int32 Reference, TSpan<const int64> Computed, FUIData& Out) = 0;
            virtual void Write(int32 Reference, TSpan<const int64> Computed, const FUIData& Value) = 0;
            virtual void Run(FName Command, TSpan<const FUIData> Arguments) = 0;
            // For a function that is not built in.
            virtual void Call(FName Function, TSpan<const FUIData> Arguments, FUIData& Out) = 0;
        protected:
            ~IScope() = default;
        };

        // Null when the text does not make sense, with the reason in OutProblem.
        NODISCARD RUNTIME_API static TSharedPtr<const FUIExpression> Parse(FStringView Text, EForm Form, FString& OutProblem);
        RUNTIME_API void Evaluate(IScope& Scope, FUIData& Out) const;
        NODISCARD TSpan<const FReference> GetReferences() const { return References; }
        // The functions it needs that are not built in.
        NODISCARD TSpan<const FName> GetFunctions() const { return Functions; }
        // True for a lone variable, which is the only thing a page can write back to.
        NODISCARD bool IsVariable() const { return Program.Num() == 1 && Program[0].Op == EOp::Read; }

    private:

        enum class EOp : uint8
        {
            Literal, Read, Write, Run, Append,
            Add, Subtract, Multiply, Divide, Modulo, Negate, Not, ToBool,
            Less, LessEqual, Greater, GreaterEqual, Equal, NotEqual,
            // Both keep the value they looked at when they jump.
            JumpIfFalse, JumpIfTrue,
            SkipIfFalse, Skip,
            Lower, Upper, Format, Round, Call,
        };

        struct FStep
        {
            EOp   Op;
            uint8 Count = 0;
            int32 Operand = 0;
        };

        friend class FUIExpressionParser;

        TVector<FStep>      Program;
        TVector<FUIData>    Literals;
        TVector<FReference> References;
        TVector<FName>      Commands;
        TVector<FName>      Functions;
    };
}
