#pragma once
#include "Assets/Factories/Factory.h"
#include "Containers/String.h"
#include "Assets/AssetTypes/Textures/TextureAtlas.h"
#include "TextureAtlasFactory.generated.h"

namespace Lumina
{
    REFLECT()
    class CTextureAtlasFactory : public CFactory
    {
        GENERATED_BODY()
    public:

        TStrongObjectPtr<CObject> CreateNew(const FName& Name, CPackage* Package) override;
        CClass* GetAssetClass() const override { return CTextureAtlas::StaticClass(); }
        FString GetAssetName() const override { return "Texture Atlas"; }
        FString GetAssetDescription() const override
        {
            return "Packs a list of textures into one 2D texture with mips, and repacks itself when any of them is "
                   "reimported. Look a sprite's UV rectangle up by its texture's name.";
        }
        FString GetCategory() const override { return "Texture"; }
        FStringView GetDefaultAssetCreationName() override { return "NewTextureAtlas"; }

        // Packs SourceTextures into one sheet and cooks it with the atlas's own settings, leaving the asset untouched on failure.
        static EDITOR_API bool Rebuild(CTextureAtlas* Atlas);

        // Rebuilds every auto-rebuilding atlas that packs Changed, loading the ones the registry knows of but nothing holds.
        static EDITOR_API uint32 RebuildAtlasesUsing(const CTexture* Changed);
    };
}
