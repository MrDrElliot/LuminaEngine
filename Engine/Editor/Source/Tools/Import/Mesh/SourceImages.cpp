#include "EditorPCH.h"
#include "SourceImages.h"

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/Factories/TextureFactory/TextureFactory.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Memory/Memcpy.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/Import/ImportPaths.h"
#include "Tools/Import/SourceScene.h"
#include "Tools/Import/TextureImporter.h"

namespace Lumina::Import::Mesh
{
    namespace
    {
        // Directory and extension are stripped, leaving the prefix and a clean stem.
        FFixedString TextureAssetName(FStringView Raw)
        {
            const int32 Slash = Raw.FindLastOf("/\\");
            FStringView Stem = (Slash == Constants::kIndexNone) ? Raw : Raw.Mid(Slash + 1);
            const int32 Dot = Stem.FindLastOf('.');
            if (Dot != Constants::kIndexNone && Dot > 0)
            {
                Stem = Stem.Mid(0, Dot);
            }
            return FFixedString(*Import::MakeAssetName("T_", Stem));
        }

        bool SourceBytesChanged(CTexture* Texture, const FSourceImage& Image)
        {
            TVector<uint8> FileBytes;
            TSpan<const uint8> Bytes = Image.Bytes;
            if (Bytes.IsEmpty())
            {
                if (Image.ResolvedPath.IsEmpty() || !FileHelper::LoadFileToArray(FileBytes, *Image.ResolvedPath))
                {
                    return false;
                }
                Bytes = TSpan<const uint8>(FileBytes.GetData(), FileBytes.Num());
            }

            // A texture imported before sources were kept has nothing to compare against, so the new bytes win.
            if (!Texture->LoadSourceFileBytes())
            {
                return true;
            }
            const TVector<uint8>& Stored = Texture->GetSourceFileBytes();
            return Stored.Num() != Bytes.Num() || Memory::Memcmp(Stored.GetData(), Bytes.GetData(), (size_t)Bytes.Num()) != 0;
        }
    }

    FImportedImages ImportSourceImages(FMeshImportData& Data, const FFixedString& TexturesDir)
    {
        FImportedImages Imported;
        Imported.Textures.SetNum(Data.Images.Num(), nullptr);

        for (const FMeshImportMaterial& Material : Data.Materials)
        {
            if (Material.AlphaMode == EImportAlphaMode::Mask && Data.Images.IsValidIndex(Material.BaseColorImage))
            {
                Data.Images[Material.BaseColorImage].AlphaCoverageCutoff = Material.AlphaCutoff;
            }
        }

        struct FTextureWork
        {
            FFixedString PackagePath;
            uint32       ImageIndex;
            bool         bNeedsCook;
        };

        TVector<FTextureWork> Work;
        Work.Reserve(Data.Images.Num());

        for (int32 i = 0; i < Data.Images.Num(); ++i)
        {
            const FSourceImage& Image = Data.Images[i];

            const FStringView NameSource = Image.ResolvedPath.IsEmpty()
                ? FStringView(*Image.Key, Image.Key.Len())
                : VFS::FileName(Image.ResolvedPath, true);

            FFixedString PackagePath = Paths::Combine(TexturesDir, *TextureAssetName(NameSource));

            const bool bAlreadyExists = (FindObject<CPackage>(PackagePath) != nullptr);

            // Images are deduplicated by key already, so a name collision here is always two different textures.
            if (!bAlreadyExists)
            {
                PackagePath = Import::PathReservations::Reserve(PackagePath);
            }

            CPackage::AddPackageExt(PackagePath);

            Work.Emplace(Move(PackagePath), (uint32)i, !bAlreadyExists);
        }

        auto MakeCookRequest = [](const FSourceImage& Image)
        {
            Import::Textures::FTextureCookRequest CookRequest;
            CookRequest.EmbeddedBytes       = Image.Bytes;
            // Embedded payloads have no file, so the key only feeds the color-space heuristic and is not stored.
            CookRequest.SourcePath          = Image.ResolvedPath.IsEmpty() ? Image.Key : Image.ResolvedPath;
            CookRequest.ColorSpace          = Image.IntendedColorSpace;
            CookRequest.AlphaCoverageCutoff = Image.AlphaCoverageCutoff;
            return CookRequest;
        };

        TVector<TStrongObjectPtr<CTexture>> Cooked(Work.Num());

        Jobs::ParallelFor((uint32)Work.Num(), [&](uint32 i)
        {
            const FTextureWork& W = Work[i];
            if (!W.bNeedsCook)
            {
                return;
            }

            Import::Textures::FTextureCookRequest CookRequest = MakeCookRequest(Data.Images[W.ImageIndex]);
            // Creating a GPU image here would queue a copy against an image this import destroys first.
            CookRequest.bCreateGPUResource  = false;

            Cooked[i] = Import::Textures::ImportTextureAsset(W.PackagePath, CookRequest);
        }, 1);

        for (int32 i = 0; i < Work.Num(); ++i)
        {
            const FTextureWork& W = Work[i];
            CTexture* Texture = Cooked[i].Get();
            if (Texture != nullptr)
            {
                Imported.Created.Add(Texture);
            }
            else if (W.bNeedsCook)
            {
                Import::PathReservations::Release(W.PackagePath);
            }

            // Skipped because the asset already existed, or a duplicate destination in this batch.
            if (Texture == nullptr)
            {
                Texture = LoadObject<CTexture>(W.PackagePath);
                const FSourceImage& Image = Data.Images[W.ImageIndex];
                if (Texture != nullptr && !W.bNeedsCook && SourceBytesChanged(Texture, Image))
                {
                    // Live and possibly bound, so it gets its GPU image back from this cook rather than a later load.
                    Import::Textures::FTextureCookRequest CookRequest = MakeCookRequest(Image);
                    CookRequest.bCreateGPUResource = true;
                    if (CTextureFactory::CookIntoTexture(Texture, CookRequest))
                    {
                        Imported.Recooked.Add(Texture);
                    }
                    else
                    {
                        LOG_WARN("[Import] '{}' changed in the source but could not be recooked; it keeps its old pixels.", Texture->GetName());
                    }
                }
            }
            Imported.Textures[W.ImageIndex] = Texture;
        }

        if (!Imported.Recooked.IsEmpty())
        {
            LOG_INFO("[Import] recooked {} texture(s) whose source changed.", (uint32)Imported.Recooked.Num());
        }
        return Imported;
    }
}
