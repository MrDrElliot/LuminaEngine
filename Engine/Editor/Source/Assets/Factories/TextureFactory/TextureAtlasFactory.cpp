#include "EditorPCH.h"
#include "TextureAtlasFactory.h"
#include "TextureFactory.h"
#include "Assets/AssetEvents.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialCompileQueue.h"
#include "Assets/AssetTypes/Textures/TextureArray.h"
#include "Assets/AssetTypes/Textures/TextureRenderTarget.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/Package/Package.h"
#include "Renderer/RenderManager.h"
#include "Tools/Image/RectPacker.h"
#include "UI/Tools/NodeGraph/Material/MaterialGraphCompile.h"
#include "Log/Log.h"

namespace Lumina
{
    namespace
    {
        // Keeps every block of a block-compressed sheet inside one sprite's slot.
        constexpr uint32 kBlockAlignment = 4;

        struct FDecodedSprite
        {
            CTexture* Source = nullptr;
            Import::Textures::FTextureImportResult Image;
        };

        bool CanPack(const CTextureAtlas* Atlas, const CTexture* Source)
        {
            if (Source == nullptr)
            {
                LOG_WARN("TextureAtlasFactory: '{0}' has an empty source slot, skipped.", *Atlas->GetName());
                return false;
            }

            // An atlas inside an atlas could form a cycle that repacks forever.
            if (Source->IsA<CTextureAtlas>() || Source->IsA<CTextureArray>() || Source->IsA<CTextureRenderTarget>())
            {
                LOG_WARN("TextureAtlasFactory: '{0}' skips '{1}', only plain textures can be packed.",
                         *Atlas->GetName(), *Source->GetName());
                return false;
            }
            return true;
        }

        bool SpriteRectsChanged(const TVector<SAtlasSprite>& Before, const TVector<SAtlasSprite>& After)
        {
            if (Before.Num() != After.Num())
            {
                return true;
            }
            for (const SAtlasSprite& Sprite : After)
            {
                const bool bSame = Algo::AnyOf(Before, [&Sprite](const SAtlasSprite& Old)
                {
                    return Old.Name == Sprite.Name && Old.UVRect == Sprite.UVRect;
                });
                if (!bSame)
                {
                    return true;
                }
            }
            return false;
        }

        // An AtlasSprite node compiles its sprite's rectangle in, so a material holding a stale one samples the wrong texels.
        void RecompileMaterialsUsing(const CTextureAtlas* Atlas)
        {
            QueueDependentMaterialRecompiles(Atlas->GetGUID());

            // Loaded materials too, since one edited since its last save is missing from the registry's references.
            if (FRenderManager* Renderer = TryRender())
            {
                for (TObjectIterator<CMaterial> It; It; ++It)
                {
                    const CMaterial* Material = *It;
                    if (Material != nullptr && Material->ReferencesTexture(Atlas))
                    {
                        Renderer->GetMaterialCompileQueue().QueueDependencyRecompile(Material->GetGUID());
                    }
                }
            }
        }

        // Writes the sprite and stretches its outer texels across the padding, so filtering at the edge samples the sprite.
        void BlitExtruded(TVector<uint8>& Sheet, uint32 SheetWidth, uint32 SheetHeight, const Import::Textures::FTextureImportResult& Image, FUIntVector2 Position, uint32 Padding)
        {
            const int64 Width  = Image.Dimensions.x;
            const int64 Height = Image.Dimensions.y;
            const int64 MinY = Math::Max<int64>((int64)Position.y - Padding, 0);
            const int64 MaxY = Math::Min<int64>((int64)Position.y + Height + Padding, SheetHeight);
            const int64 MinX = Math::Max<int64>((int64)Position.x - Padding, 0);
            const int64 MaxX = Math::Min<int64>((int64)Position.x + Width + Padding, SheetWidth);

            for (int64 Y = MinY; Y < MaxY; ++Y)
            {
                const int64 SourceY = Math::Clamp<int64>(Y - Position.y, 0, Height - 1);
                for (int64 X = MinX; X < MaxX; ++X)
                {
                    const int64 SourceX = Math::Clamp<int64>(X - Position.x, 0, Width - 1);
                    Memory::Memcpy(Sheet.GetData() + (Y * SheetWidth + X) * 4, Image.Pixels.GetData() + (SourceY * Width + SourceX) * 4, 4);
                }
            }
        }
    }

    TStrongObjectPtr<CObject> CTextureAtlasFactory::CreateNew(const FName& Name, CPackage* Package)
    {
        TStrongObjectPtr<CTextureAtlas> Atlas = NewObject<CTextureAtlas>(Package, Name);
        if (Atlas != nullptr && Atlas->TextureResource == nullptr)
        {
            // The texture editor reads the extent before anything is packed, and PostLoad dereferences it.
            Atlas->TextureResource = MakeUnique<FTextureResource>();
        }
        return Atlas;
    }

    bool CTextureAtlasFactory::Rebuild(CTextureAtlas* Atlas)
    {
        if (Atlas == nullptr)
        {
            return false;
        }

        TVector<FDecodedSprite> Decoded;
        Decoded.Reserve(Atlas->SourceTextures.Num());
        for (const TStrongObjectPtr<CTexture>& Source : Atlas->SourceTextures)
        {
            CTexture* Texture = Source.Get();
            if (!CanPack(Atlas, Texture))
            {
                continue;
            }
            if (Algo::AnyOf(Decoded, [Texture](const FDecodedSprite& Sprite) { return Sprite.Source == Texture; }))
            {
                continue;
            }

            FDecodedSprite& Sprite = Decoded.EmplaceGetRef();
            Sprite.Source = Texture;
            if (!CTextureFactory::DecodeAdjustedImage(Texture, Sprite.Image))
            {
                LOG_ERROR("TextureAtlasFactory: '{0}' could not decode '{1}'.", *Atlas->GetName(), *Texture->GetName());
                return false;
            }
        }

        if (Decoded.IsEmpty())
        {
            LOG_ERROR("TextureAtlasFactory: '{0}' has no textures to pack.", *Atlas->GetName());
            return false;
        }

        TVector<FUIntVector2> Sizes;
        Sizes.Reserve(Decoded.Num());
        for (const FDecodedSprite& Sprite : Decoded)
        {
            Sizes.Add(Sprite.Image.Dimensions);
        }

        RectPacker::FPackSettings Settings;
        Settings.MaxSize     = (uint32)Math::Max(Atlas->MaxAtlasSize, 1);
        Settings.Padding     = (uint32)Math::Max(Atlas->Padding, 0);
        Settings.Alignment   = kBlockAlignment;
        Settings.bPowerOfTwo = Atlas->bPowerOfTwo;

        TOptional<RectPacker::FPackResult> Packed = RectPacker::Pack(Sizes, Settings);
        if (!Packed.IsSet())
        {
            LOG_ERROR("TextureAtlasFactory: '{0}' cannot fit {1} sprites within {2}x{2}. Raise Max Atlas Size, "
                      "lower Padding, or cap the sources with their Max Texture Size.",
                      *Atlas->GetName(), Decoded.Num(), Settings.MaxSize);
            return false;
        }

        const FUIntVector2 SheetSize = Packed->Size;
        TVector<uint8> Sheet;
        Sheet.SetNumZeroed((int64)SheetSize.x * SheetSize.y * 4);

        TVector<SAtlasSprite> Sprites;
        Sprites.Reserve(Decoded.Num());
        for (int32 i = 0; i < (int32)Decoded.Num(); ++i)
        {
            const FDecodedSprite& Source = Decoded[i];
            const FUIntVector2 Position = Packed->Positions[i];
            const FUIntVector2 Size     = Source.Image.Dimensions;
            BlitExtruded(Sheet, SheetSize.x, SheetSize.y, Source.Image, Position, Settings.Padding);

            SAtlasSprite& Sprite = Sprites.EmplaceGetRef();
            Sprite.Name      = Source.Source->GetName();
            Sprite.PixelRect = FVector4((float)Position.x, (float)Position.y, (float)Size.x, (float)Size.y);
            Sprite.UVRect    = FVector4(
                (float)Position.x / SheetSize.x,
                (float)Position.y / SheetSize.y,
                (float)(Position.x + Size.x) / SheetSize.x,
                (float)(Position.y + Size.y) / SheetSize.y);
        }

        // Sources resolved their own Auto at import, so the sheet follows the first one rather than its empty source path.
        if (Atlas->ColorSpace == ETextureColorSpace::Auto)
        {
            Atlas->ColorSpace = Decoded[0].Source->ColorSpace;
        }

        Import::Textures::FTextureImportResult SheetImage;
        SheetImage.Pixels     = Move(Sheet);
        SheetImage.Dimensions = SheetSize;
        SheetImage.Format     = EFormat::RGBA8_UNORM;
        if (!CTextureFactory::CookFromSource(Atlas, SheetImage))
        {
            LOG_ERROR("TextureAtlasFactory: '{0}' failed to cook its {1}x{2} sheet.", *Atlas->GetName(), SheetSize.x, SheetSize.y);
            return false;
        }

        const bool bRectsChanged = SpriteRectsChanged(Atlas->Sprites, Sprites);
        Atlas->Sprites = Move(Sprites);
        if (bRectsChanged)
        {
            RecompileMaterialsUsing(Atlas);
        }

        // A new sheet size takes a new bindless slot, so materials holding the old one have to rebind.
        AssetEvents::BroadcastAssetDataChanged(Atlas);

        LOG_INFO("TextureAtlasFactory: packed {0} sprites into '{1}' at {2}x{3}.",
                 Atlas->Sprites.Num(), *Atlas->GetName(), SheetSize.x, SheetSize.y);
        return true;
    }

    uint32 CTextureAtlasFactory::RebuildAtlasesUsing(const CTexture* Changed)
    {
        if (Changed == nullptr || Changed->IsA<CTextureAtlas>())
        {
            return 0;
        }

        // Loading them puts every referencing atlas in the iterator below.
        TVector<TStrongObjectPtr<CTextureAtlas>> Loaded;
        const FName AtlasClass = CTextureAtlas::StaticClass()->GetName();
        for (const FAssetDataPtr& Referencer : FAssetRegistry::Get().GetReferencersOf(Changed->GetGUID()))
        {
            if (Referencer != nullptr && Referencer->AssetClass == AtlasClass)
            {
                if (CTextureAtlas* Atlas = LoadObject<CTextureAtlas>(Referencer->AssetGUID))
                {
                    Loaded.Add(Atlas);
                }
            }
        }

        uint32 Rebuilt = 0;
        for (TObjectIterator<CTextureAtlas> It; It; ++It)
        {
            CTextureAtlas* Atlas = *It;
            if (Atlas == nullptr || !Atlas->bAutoRebuild || Atlas->HasAnyFlag(OF_DefaultObject))
            {
                continue;
            }

            const bool bUsesChanged = Algo::AnyOf(Atlas->SourceTextures, [Changed](const TStrongObjectPtr<CTexture>& Source)
            {
                return Source.Get() == Changed;
            });
            if (bUsesChanged && Rebuild(Atlas))
            {
                ++Rebuilt;
            }
        }
        return Rebuilt;
    }
}
