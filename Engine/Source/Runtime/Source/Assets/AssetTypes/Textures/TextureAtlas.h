#pragma once

#include "Texture.h"
#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "TextureAtlas.generated.h"

namespace Lumina
{
    REFLECT()
    struct RUNTIME_API SAtlasSprite
    {
        GENERATED_BODY()

        // The source texture's asset name, which is what FindSprite looks up.
        PROPERTY(ReadOnly, Category = "Sprite")
        FName Name;

        // Texel-space placement on the sheet as X, Y, Width, Height.
        PROPERTY(ReadOnly, Category = "Sprite")
        FVector4 PixelRect = FVector4(0.0f);

        // Normalized placement as MinU, MinV, MaxU, MaxV.
        PROPERTY(ReadOnly, Category = "Sprite")
        FVector4 UVRect = FVector4(0.0f);
    };

    // One 2D texture holding many source textures, so a material, particle system or UI draws them from a single binding.
    REFLECT()
    class RUNTIME_API CTextureAtlas : public CTexture
    {
        GENERATED_BODY()

    public:

        // Null when no sprite of that name was packed.
        const SAtlasSprite* FindSprite(const FName& SpriteName) const;

        // MinU, MinV, MaxU, MaxV of the named sprite, or the whole sheet when it is missing.
        FUNCTION()
        FVector4 GetSpriteUVRect(const FName& SpriteName) const;

        FUNCTION()
        int32 GetNumSprites() const { return (int32)Sprites.Num(); }

        // Packing is by size, so this order only decides the order of the sprite table.
        PROPERTY(Editable, EditorOnly, Category = "Atlas", RequiresRecook)
        TVector<TStrongObjectPtr<CTexture>> SourceTextures;

        // Repacks whenever a source texture is reimported or recooked in the editor.
        PROPERTY(Editable, EditorOnly, Category = "Atlas")
        bool bAutoRebuild = true;

        // Texels between sprites, filled by stretching each sprite's edge so filtering and lower mips do not bleed.
        PROPERTY(Editable, Category = "Atlas", ClampMin = 0, ClampMax = 64, RequiresRecook)
        int32 Padding = 2;

        PROPERTY(Editable, Category = "Atlas", ClampMin = 64, ClampMax = 16384, RequiresRecook)
        int32 MaxAtlasSize = 4096;

        PROPERTY(Editable, Category = "Atlas", RequiresRecook)
        bool bPowerOfTwo = true;

        PROPERTY(ReadOnly, Category = "Sprites")
        TVector<SAtlasSprite> Sprites;
    };
}
