#include "RuntimePCH.h"
#include "Compression.h"

#include "Log/Log.h"
#include "zstd.h"

namespace Lumina::Compression
{
    namespace
    {
        // Reused per thread, since a context carries working memory that costs more to allocate than a small frame does to compress.
        struct FZstdContexts
        {
            FZstdContexts() = default;
            ~FZstdContexts()
            {
                ZSTD_freeCCtx(CCtx);
                ZSTD_freeDCtx(DCtx);
            }
            FZstdContexts(const FZstdContexts&) = delete;
            FZstdContexts& operator=(const FZstdContexts&) = delete;

            ZSTD_CCtx* Compress()
            {
                if (CCtx == nullptr) { CCtx = ZSTD_createCCtx(); }
                return CCtx;
            }

            ZSTD_DCtx* Decompress()
            {
                if (DCtx == nullptr) { DCtx = ZSTD_createDCtx(); }
                return DCtx;
            }

            ZSTD_CCtx* CCtx = nullptr;
            ZSTD_DCtx* DCtx = nullptr;
        };

        thread_local FZstdContexts GZstdContexts;
    }

    bool CompressZstd(TSpan64<const uint8> Source, int32 Level, TVector<uint8>& Out)
    {
        Out.SetNum(IntCastChecked<int32>(ZSTD_compressBound(Source.Num())));

        ZSTD_CCtx* Context = GZstdContexts.Compress();
        ZSTD_CCtx_reset(Context, ZSTD_reset_session_and_parameters);
        ZSTD_CCtx_setParameter(Context, ZSTD_c_compressionLevel, Level);
        ZSTD_CCtx_setParameter(Context, ZSTD_c_checksumFlag, 1);
        const size_t Written = ZSTD_compress2(Context, Out.GetData(), Out.Num(), Source.GetData(), Source.Num());
        if (ZSTD_isError(Written))
        {
            LOG_ERROR("zstd could not compress {} bytes: {}", Source.Num(), ZSTD_getErrorName(Written));
            Out.Reset();
            return false;
        }

        Out.SetNum(IntCastChecked<int32>(Written));
        return true;
    }

    bool DecompressZstd(TSpan64<const uint8> Source, TSpan64<uint8> Out)
    {
        const size_t Read = ZSTD_decompressDCtx(GZstdContexts.Decompress(), Out.GetData(), Out.Num(), Source.GetData(), Source.Num());
        if (ZSTD_isError(Read))
        {
            LOG_ERROR("zstd could not decompress {} bytes: {}", Source.Num(), ZSTD_getErrorName(Read));
            return false;
        }
        return static_cast<int64>(Read) == Out.Num();
    }

    int64 GetZstdDecompressedSize(TSpan64<const uint8> Source)
    {
        const unsigned long long Size = ZSTD_getFrameContentSize(Source.GetData(), Source.Num());
        return Size == ZSTD_CONTENTSIZE_UNKNOWN || Size == ZSTD_CONTENTSIZE_ERROR || Size > static_cast<uint64>(TNumericLimits<int64>::Max()) ? -1 : static_cast<int64>(Size);
    }
}
