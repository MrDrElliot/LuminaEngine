#pragma once

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Templates/Optional.h"
#include "Renderer/Format.h"
#include "Renderer/RHITexture.h"

namespace Lumina::Import::Textures
{
    struct FTextureImportResult
    {
        TVector64<uint8>    Pixels;
        FUIntVector2        Dimensions;
        EFormat             Format;
    };

    /** One texture cook. Bytes win when present (mesh-embedded); otherwise the file at SourcePath is read. */
    struct FTextureCookRequest
    {
        TSpan<const uint8> EmbeddedBytes;
        FFixedString       SourcePath;
        ETextureColorSpace ColorSpace         = ETextureColorSpace::Auto;

        // Above zero, the texture preserves alpha-test coverage at this cutoff through its mips.
        float              AlphaCoverageCutoff = 0.0f;

        /**
         * Whether to also create the GPU image and upload the cooked mips. An importer wants this off:
         * the package only needs the CPU mip chain, CTexture::PostLoad creates the image on first real
         * use, and uploads queued for an image the import is about to destroy fault the copy engine.
         */
        bool bCreateGPUResource = true;
    };

    /** Resamples an imported image to TargetSize in place. No-op for an unsupported layout or a no-op size. */
    RUNTIME_API void ResizeImportResult(FTextureImportResult& Source, FUIntVector2 TargetSize);

    /** Reverses row order in place, for sources whose rows run bottom-up. */
    RUNTIME_API void FlipImportResultVertical(FTextureImportResult& Source);

    /** Reverses texel order within each row, in place. */
    RUNTIME_API void FlipImportResultHorizontal(FTextureImportResult& Source);

    /** Size with its longest edge capped at MaxDimension, aspect preserved. MaxDimension 0 means no cap. */
    RUNTIME_API FUIntVector2 ClampToMaxDimension(FUIntVector2 Size, uint32 MaxDimension);

    /** The float format for an HDR image with this many channels, or NullOpt for a count stb never decodes. */
    RUNTIME_API TOptional<EFormat> GetHDRChannelFormat(int Channels);

    /** Gets an image's raw pixel data */
    RUNTIME_API TOptional<FTextureImportResult> ImportTexture(FStringView RawFilePath, bool bFlipVertical = true, FUIntVector2 Size = {});
    RUNTIME_API TOptional<FTextureImportResult> ImportTexture(TSpan<const uint8> ImageData, bool bFlipVertical = true, FUIntVector2 Size = {});

    /** Decodes a file straight into the global texture heap; ImTextureID = ResourceID(). */
    NODISCARD RUNTIME_API RHI::FManagedTexture CreateTextureFromImport(FStringView RawFilePath, bool bFlipVerticalOnLoad = true, FUIntVector2 Size = {});
}
