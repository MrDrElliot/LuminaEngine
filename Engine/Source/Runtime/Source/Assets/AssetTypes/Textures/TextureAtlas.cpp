#include "RuntimePCH.h"
#include "TextureAtlas.h"

namespace Lumina
{
    const SAtlasSprite* CTextureAtlas::FindSprite(const FName& SpriteName) const
    {
        for (const SAtlasSprite& Sprite : Sprites)
        {
            if (Sprite.Name == SpriteName)
            {
                return &Sprite;
            }
        }
        return nullptr;
    }

    FVector4 CTextureAtlas::GetSpriteUVRect(const FName& SpriteName) const
    {
        const SAtlasSprite* Sprite = FindSprite(SpriteName);
        return Sprite != nullptr ? Sprite->UVRect : FVector4(0.0f, 0.0f, 1.0f, 1.0f);
    }
}
