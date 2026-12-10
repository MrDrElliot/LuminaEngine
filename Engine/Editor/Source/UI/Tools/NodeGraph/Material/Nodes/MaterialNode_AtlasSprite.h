#pragma once
#include "MaterialNodeExpression.h"
#include "MaterialNode_TextureSample.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Assets/AssetTypes/Textures/TextureAtlas.h"
#include "MaterialNode_AtlasSprite.generated.h"

namespace Lumina
{
    REFLECT()
    class CMaterialExpression_AtlasSprite : public CMaterialExpression
    {
        GENERATED_BODY()
    public:

        void BuildNode() override;
        FFixedString GetNodeCategory() const override { return "Textures"; }
        void* GetNodeDefaultValue() override { return &Atlas; }
        FStringView GetNodeDisplayName() const override { return "AtlasSprite"; }
        FStringView GetNodeTooltip() const override
        {
            return "Samples one sprite of a Texture Atlas. UV 0 to 1 spans that sprite, so it drops in where a "
                   "TextureSample of the sprite's own texture was. Right-click the node to pick the sprite. "
                   "The sprite's rectangle is compiled in, and the material recompiles when the atlas repacks.";
        }
        void GenerateDefinition(FMaterialCompiler& Compiler) override;
        void SetNodeValue(void* Value) override;
        void DrawNodeBody() override;
        void DrawContextMenu() override;

        PROPERTY(Editable, Category = "Texture")
        TStrongObjectPtr<CTextureAtlas> Atlas;

        // The sprite's source texture name, as listed in the atlas editor.
        PROPERTY(Editable, Category = "Texture")
        FName Sprite;

        // Clamping stops a sprite on the sheet's border from filtering in texels from the opposite border.
        PROPERTY(Editable, Category = "Texture")
        EMaterialSampler Sampler = EMaterialSampler::LinearClamp;

        CMaterialInput* UV = nullptr;
    };
}
