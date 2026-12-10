#include "MaterialNode_AtlasSprite.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompiler.h"

namespace Lumina
{
    void CMaterialExpression_AtlasSprite::BuildNode()
    {
        UV = BuildTextureSamplePins(this);
    }

    void CMaterialExpression_AtlasSprite::GenerateDefinition(FMaterialCompiler& Compiler)
    {
        const EMaterialSampler Resolved = ResolveMaterialSampler(Sampler, Atlas.Get());
        Compiler.AtlasSpriteSample(FullName, Atlas.Get(), Sprite, UV, this, MaterialSamplerToSlang(Resolved));
    }

    void CMaterialExpression_AtlasSprite::SetNodeValue(void* Value)
    {
        Atlas = (CTextureAtlas*)Value;
    }

    void CMaterialExpression_AtlasSprite::DrawNodeBody()
    {
        if (!Atlas.IsValid() || Atlas->GetResourceID() < 0)
        {
            return;
        }

        const SAtlasSprite* Found = Atlas->FindSprite(Sprite);
        if (Found == nullptr)
        {
            ImGui::TextDisabled("Right-click to pick a sprite");
            return;
        }

        // Fitted to the sprite's aspect so a strip does not preview as a square.
        const float Width  = Found->PixelRect.z;
        const float Height = Found->PixelRect.w;
        const float Scale  = 126.0f / Math::Max(Math::Max(Width, Height), 1.0f);
        ImGuiX::TextureImage(Atlas.Get(), ImVec2(Width * Scale, Height * Scale),
                             ImVec2(Found->UVRect.x, Found->UVRect.y), ImVec2(Found->UVRect.z, Found->UVRect.w));
    }

    void CMaterialExpression_AtlasSprite::DrawContextMenu()
    {
        if (!Atlas.IsValid() || Atlas->Sprites.IsEmpty())
        {
            ImGui::BeginDisabled();
            ImGui::MenuItem("Sprite (assign a packed atlas first)");
            ImGui::EndDisabled();
            return;
        }

        if (ImGui::BeginMenu("Sprite"))
        {
            for (const SAtlasSprite& Entry : Atlas->Sprites)
            {
                if (ImGui::MenuItem(*Entry.Name.ToString(), nullptr, Entry.Name == Sprite))
                {
                    Sprite = Entry.Name;
                }
            }
            ImGui::EndMenu();
        }
    }
}
