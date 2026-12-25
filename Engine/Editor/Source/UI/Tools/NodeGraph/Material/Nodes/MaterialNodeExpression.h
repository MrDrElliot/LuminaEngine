#pragma once
#include "MaterialGraphNode.h"
#include "UI/Tools/NodeGraph/Material/MaterialInput.h"
#include "UI/Tools/NodeGraph/Material/MaterialOutput.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"
#include "MaterialNodeExpression.generated.h"

namespace Lumina
{
    // Family base; concrete expressions derive from it. NotPlaceable does not inherit.
    REFLECT(NotPlaceable, Abstract)
    class CMaterialExpression : public CMaterialGraphNode
    {
        GENERATED_BODY()

    public:

        void BuildNode() override;
        void DrawNodeTitleBar() override;

        // A named parameter is titled by its name, as the title bar shows it.
        FString GetNodeTitleText() const override;

        // Null when the node has no parameter, and non-const because the title bar's inline rename writes through it.
        virtual FName* GetParameterName() { return nullptr; }

        FMaterialOutput* Output;

        /** When true, this expression's result varies per-instance at runtime via dynamic parameters. */
        PROPERTY(Editable, Category = "Dynamic")
        bool bDynamic = false;

    private:

        // Draws the F2 rename field in place of the title, writing Out on commit.
        void DrawParameterRename(FName& Out);

        // true only while this node's title bar is an edit field.
        bool bRenamingParameter = false;
        bool bParameterRenameNeedsFocus = false;
        FString ParameterRenameText;
    };

    // Shared base for the binary/unary math nodes; not a node in its own right.
    REFLECT(NotPlaceable, Abstract)
    class CMaterialExpression_Math : public CMaterialExpression
    {
        GENERATED_BODY()

    public:

        void BuildNode() override;

        FFixedString GetNodeCategory() const override { return "Math"; }

        void BuildUnaryPins();
        void BuildBinaryPins(const char* NameA = "X", const char* NameB = "Y");

        FMaterialInput* A = nullptr;
        FMaterialInput* B = nullptr;

        // ConstA and ConstB hold the first two pins' values, so a third pin's value is a member of the node that adds it.
        static constexpr uint32 kThirdPin = 2;

        /** Constant value used for the A input when no pin is connected. */
        PROPERTY(Editable, Category = "Value")
        float ConstA = 0;

        /** Constant value used for the B input when no pin is connected. */
        PROPERTY(Editable, Category = "Value")
        float ConstB = 0;
    };
}
