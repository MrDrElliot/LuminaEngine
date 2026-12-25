#include "MaterialNode_Triplanar.h"
#include "Assets/AssetTypes/Textures/TextureArray.h"
#include "Core/Object/Cast.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"

#include "MaterialNodePinHelpers.h"

namespace Lumina
{
    void CMaterialExpression_TriplanarSample::BuildNode()
    {
        // Same pin layout as TextureSample, so the masked outputs resolve against the one float4 it declares.
        MakeOut(this, "RGBA", EMaterialInputType::Texture, EComponentMask::RGBA);

        TextureHandle = MakeIn(this, "Texture", EMaterialInputType::TextureHandle);
        Position  = MakeIn(this, "Position", EMaterialInputType::Float3);
        Normal    = MakeIn(this, "Normal", EMaterialInputType::Float3);
        Tiling    = MakeIn(this, "Tiling");
        Sharpness = MakeIn(this, "Sharpness");

        MakeChannelOut(this, "R", EComponentMask::R);
        MakeChannelOut(this, "G", EComponentMask::G);
        MakeChannelOut(this, "B", EComponentMask::B);
        MakeChannelOut(this, "A", EComponentMask::A);
    }

    void CMaterialExpression_TriplanarSample::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        // A wired handle wins, so the asset must not claim a texture slot it will never be sampled from.
        CTexture* AssetTexture = TextureHandle->HasConnection() ? nullptr : Texture.Get();

        // Binding an array as 2D would read the null descriptor; the compiler emits the neutral value for -1.
        int32 TextureIndex = -1;
        if (AssetTexture != nullptr && AssetTexture->GetResourceID() >= 0 && !AssetTexture->IsA<CTextureArray>())
        {
            TextureIndex = bDynamic && !ParameterName.IsNone()
                         ? Compiler.BindTextureParameter(ParameterName, AssetTexture, this)
                         : Compiler.BindTexture(AssetTexture, this);
        }

        FMaterialCompiler::FTriplanarInputs Inputs;
        Inputs.TextureHandle = TextureHandle;
        Inputs.Position      = Position;
        Inputs.Normal        = Normal;
        Inputs.Tiling        = Tiling;
        Inputs.Sharpness     = Sharpness;

        const EMaterialSampler Resolved = ResolveMaterialSampler(Sampler, AssetTexture);
        Compiler.TriplanarSample(FullName, this, TextureIndex, Inputs, MaterialSamplerToSlang(Resolved), bNormalMap);
    }

    void CMaterialExpression_TriplanarSample::SetNodeValue(void* Value)
    {
        Texture = (CTexture*)Value;
    }

    void CMaterialExpression_TriplanarSample::DrawNodeBody()
    {
        if (!TextureHandle->HasConnection() && Texture.IsValid() && Texture->GetResourceID() >= 0 && !Texture->IsA<CTextureArray>())
        {
            ImGuiX::TextureImage(Texture.Get(), ImVec2(126.0f, 126.0f));
        }
    }

    void CMaterialExpression_TriplanarSample::DrawContextMenu()
    {
        const char* MenuItem = bDynamic ? "Make Static Texture" : "Make Texture Parameter";
        if (ImGui::MenuItem(MenuItem))
        {
            bDynamic = !bDynamic;
            if (bDynamic && ParameterName.IsNone())
            {
                ParameterName = "TextureParam";
            }
        }
    }
}
