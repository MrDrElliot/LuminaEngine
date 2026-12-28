#pragma once
#include "MaterialNodeExpression.h"
#include "Core/Object/ObjectMacros.h"
#include "Renderer/CustomPrimitiveData.h"
#include "MaterialNode_PrimitiveData.generated.h"

namespace Lumina
{
    REFLECT()
    class EDITOR_API CMaterialExpression_CustomPrimitiveData : public CMaterialExpression
    {
        GENERATED_BODY()
        
    public:
        
        FFixedString GetNodeCategory() const override { return "Utility"; }
        FStringView GetNodeDisplayName() const override { return "CustomPrimitiveData"; }
        FStringView GetNodeTooltip() const override;
        void GenerateDefinition(FMaterialCompiler& Compiler) override;
        
        /** Data type of the custom primitive data slot to read from the instance. */
        PROPERTY(Editable)
        ECustomPrimitiveDataType Type = ECustomPrimitiveDataType::Float;
        
    };
}
