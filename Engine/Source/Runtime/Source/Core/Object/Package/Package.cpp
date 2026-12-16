#include "Platform/Time/PlatformTime.h"
#include "RuntimePCH.h"
#include "Package.h"
#include "Core/Profiler/AssetLoadTracker.h"
#include <utility>
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectHash.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/ObjectReferenceReplacer.h"
#include "Core/Plugin/PluginManager.h"
#include "Core/Profiler/Profile.h"
#include "Memory/Memcpy.h"
#include "Memory/MemoryTracking.h"
#include "Core/Serialization/Package/PackageLoader.h"
#include "Core/Serialization/Package/PackageSaver.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "TaskSystem/TaskSystem.h"
#include "Thumbnail/PackageThumbnail.h"
#include "miniz.h"
#include "zstd.h"
#include "Log/Log.h"
#include "Core/Templates/IntegerCompare.h"


IMPLEMENT_INTRINSIC_CLASS(CPackage, CObject, RUNTIME_API)

namespace Lumina
{
    FPackageDestroyedDelegate CPackage::OnPackageDestroyed;

    namespace PackageInternal
    {
        // Legacy single-stream container (still read for packages saved before chunking landed).
        struct FCompressedPackageHeader
        {
            uint64 UncompressedSize;
            uint64 CompressedSize;
        };

        // Only slow loads are logged: a world streaming thousands of small packages would bury everything else at one line per load.
        constexpr double kSlowPackageLoadMs = 100.0;

        constexpr uint32 kPackageChunkMagic   = 0x32435A4C; // 'LZC2'
        constexpr uint32 kPackageChunkVersion = 2;
        constexpr uint32 kPackageChunkSize    = uint32(4 * Constants::kMiB); // uncompressed per chunk
        constexpr uint32 kMaxPackageChunkSize = 16u * kPackageChunkSize;

        // Deflate cannot expand a stream past about 1032 to 1, so a larger claimed size is a corrupt header.
        constexpr uint64 kMaxDeflateRatio = 1032;

        // version 1 named no codec because deflate was the only one, so it is what a v1 container holds
        enum class EPackageCodec : uint32
        {
            Deflate = 0,
            Zstd    = 1,
        };

        constexpr EPackageCodec kPackageCodec = EPackageCodec::Zstd;

        // Editor saves on every edit and wants speed, cook can afford the search; levels past 9 gained nothing on a 30x-compressing corpus.
        constexpr int kZstdLevelSave = 3;
        constexpr int kZstdLevelCook = 9;

        // Reused per thread: a context carries working memory a fresh one would allocate, which outweighs compressing a one-chunk package.
        struct FZstdContexts
        {
            ~FZstdContexts()
            {
                if (CCtx != nullptr) { ZSTD_freeCCtx(CCtx); }
                if (DCtx != nullptr) { ZSTD_freeDCtx(DCtx); }
            }
            FZstdContexts() = default;
            FZstdContexts(const FZstdContexts&) = delete;
            FZstdContexts& operator=(const FZstdContexts&) = delete;
            FZstdContexts(FZstdContexts&&) = delete;
            FZstdContexts& operator=(FZstdContexts&&) = delete;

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

        // Putting the location at the END keeps the header wire-compatible with no two-pass save.
        constexpr uint32 kBulkTrailerMagic   = 0x4B4C424C; // 'LBLK'
        constexpr uint32 kBulkTrailerVersion = 1;

        struct FPackageBulkTrailer
        {
            uint32 Magic;
            uint32 Version;
            uint64 BulkOffset;   // file offset of the raw bulk region == size of the compressed container
            uint64 BulkSize;
        };
        static_assert(std::is_trivially_copyable_v<FPackageBulkTrailer>);

        // Above the limit the tail is read first, so a huge bulk region is never pulled needlessly.
        constexpr uint64 kWholeFileReadLimit = Constants::kMiB;

        // TailBytes must be the LAST bytes of the file, and the offsets are validated against its length.
        bool ParseBulkTrailer(const uint8* TailBytes, size_t TailSize, uint64 FileSize, CPackage::FBulkRegion& Out)
        {
            Out = CPackage::FBulkRegion{};

            if (TailBytes == nullptr || TailSize < sizeof(FPackageBulkTrailer))
            {
                return false;
            }

            FPackageBulkTrailer Trailer;
            Memory::Memcpy(&Trailer, TailBytes + TailSize - sizeof(FPackageBulkTrailer), sizeof(Trailer));

            if (Trailer.Magic != kBulkTrailerMagic || Trailer.Version != kBulkTrailerVersion)
            {
                return false;
            }

            // The region has to sit entirely between the container and the trailer itself.
            const uint64 TrailerStart = FileSize - sizeof(FPackageBulkTrailer);
            if (Trailer.BulkOffset > TrailerStart || Trailer.BulkSize > TrailerStart - Trailer.BulkOffset)
            {
                LOG_ERROR("ParseBulkTrailer: bulk region (offset={}, size={}) does not fit a {}-byte file",
                    Trailer.BulkOffset, Trailer.BulkSize, FileSize);
                return false;
            }

            Out.FileOffset = (int64)Trailer.BulkOffset;
            Out.Size       = (int64)Trailer.BulkSize;
            return true;
        }

        bool CompressChunk(EPackageCodec Codec, int Level, const uint8* Src, size_t Len, TVector<uint8>& Out)
        {
            if (Codec == EPackageCodec::Zstd)
            {
                Out.SetNum(IntCastChecked<int32>(ZSTD_compressBound(Len)));

                ZSTD_CCtx* Context = GZstdContexts.Compress();
                ZSTD_CCtx_reset(Context, ZSTD_reset_session_and_parameters);
                ZSTD_CCtx_setParameter(Context, ZSTD_c_compressionLevel, Level);
                // The content checksum turns a corrupt chunk into a decompress error instead of bytes the loader and GPU driver trust.
                ZSTD_CCtx_setParameter(Context, ZSTD_c_checksumFlag, 1);
                const size_t Written = ZSTD_compress2(Context, Out.GetData(), Out.Num(), Src, Len);
                if (ZSTD_isError(Written))
                {
                    LOG_ERROR("zstd could not compress a {}-byte chunk: {}", Len, ZSTD_getErrorName(Written));
                    Out.Reset();
                    return false;
                }

                Out.SetNum(IntCastChecked<int32>(Written));
                return true;
            }

            // only reachable through SetForcedPackageCodec, which is what lets the two be compared
            const mz_ulong Bound = mz_compressBound((mz_ulong)Len);
            Out.SetNum(IntCastChecked<int32>(Bound));
            mz_ulong OutLen = Bound;
            if (mz_compress2(Out.GetData(), &OutLen, Src, (mz_ulong)Len, Level) != MZ_OK)
            {
                Out.Reset();
                return false;
            }

            Out.SetNum(IntCastChecked<int32>(OutLen));
            return true;
        }

        // Dst must already be the chunk's full uncompressed length, which the container header carries.
        bool DecompressChunk(EPackageCodec Codec, const uint8* Src, size_t SrcLen, uint8* Dst, size_t DstLen)
        {
            if (Codec == EPackageCodec::Zstd)
            {
                const size_t Read = ZSTD_decompressDCtx(GZstdContexts.Decompress(), Dst, DstLen, Src, SrcLen);
                if (ZSTD_isError(Read))
                {
                    LOG_ERROR("zstd could not decompress a chunk: {}", ZSTD_getErrorName(Read));
                    return false;
                }
                return Read == DstLen;
            }

            mz_ulong OutLen = (mz_ulong)DstLen;
            const int Ret = mz_uncompress(Dst, &OutLen, Src, (mz_ulong)SrcLen);
            return Ret == MZ_OK && OutLen == DstLen;
        }

        // test only, see SetForcedPackageCodec
        int32 GForcedCodec = -1;
        int32 GForcedLevel = 0;

        // Compress In into the chunked container; chunks compress in parallel (one task each).
        bool CompressPackageBinary(const TVector<uint8>& In, TVector<uint8>& Out, int DefaultLevel)
        {
            const EPackageCodec Codec = (GForcedCodec >= 0) ? (EPackageCodec)GForcedCodec : kPackageCodec;
            const int           Level = (GForcedCodec >= 0) ? GForcedLevel : DefaultLevel;

            LUMINA_PROFILE_SCOPE();

            const uint64 Total     = In.Num();
            const uint32 NumChunks = (Total == 0) ? 1u : (uint32)((Total + kPackageChunkSize - 1) / kPackageChunkSize);

            TVector<TVector<uint8>> ChunkBytes(NumChunks);
            TVector<uint8>          ChunkOk(NumChunks, 0);

            auto CompressOne = [&](uint32 i)
            {
                const size_t Start = (size_t)i * kPackageChunkSize;
                const size_t Len   = (Total - Start) < kPackageChunkSize ? (Total - Start) : kPackageChunkSize;
                ChunkOk[i] = CompressChunk(Codec, Level, In.GetData() + Start, Len, ChunkBytes[i]) ? 1 : 0;
            };

            if (NumChunks <= 1)
            {
                CompressOne(0);
            }
            else
            {
                Jobs::ParallelFor(NumChunks, CompressOne, 1);
            }

            for (uint32 i = 0; i < NumChunks; ++i)
            {
                if (ChunkOk[i] == 0)
                {
                    LOG_ERROR("CompressPackageBinary: chunk {} failed to compress", i);
                    Out.Reset();
                    return false;
                }
            }

            const size_t TotalCompressed = Algo::Accumulate(ChunkBytes, size_t(0),
                [](const TVector<uint8>& Chunk) { return Chunk.Num(); });

            const size_t HeaderBytes = sizeof(uint32) * 3 + sizeof(uint64) + sizeof(uint32) * 2
                                     + (size_t)NumChunks * sizeof(uint32);
            Out.SetNum(IntCastChecked<int32>(HeaderBytes + TotalCompressed));

            uint8* P = Out.GetData();
            auto WriteU32 = [&P](uint32 V) { Memory::Memcpy(P, &V, sizeof(V)); P += sizeof(V); };
            auto WriteU64 = [&P](uint64 V) { Memory::Memcpy(P, &V, sizeof(V)); P += sizeof(V); };

            WriteU32(kPackageChunkMagic);
            WriteU32(kPackageChunkVersion);
            WriteU32((uint32)Codec);
            WriteU64(Total);
            WriteU32(kPackageChunkSize);
            WriteU32(NumChunks);
            for (const TVector<uint8>& Chunk : ChunkBytes)
            {
                WriteU32((uint32)Chunk.Num());
            }
            for (const TVector<uint8>& Chunk : ChunkBytes)
            {
                Memory::Memcpy(P, Chunk.GetData(), Chunk.Num());
                P += Chunk.Num();
            }

            return true;
        }

        bool DecompressChunkedPackage(const TVector<uint8>& Raw, TVector<uint8>& Out)
        {
            const uint8*  P     = Raw.GetData();
            const int64   Size  = Raw.Num();
            int64         Off   = 0;

            // a v1 container has no codec word, so the fixed part is one u32 shorter there
            constexpr int64 MinHeader = sizeof(uint32) * 2 + sizeof(uint64) + sizeof(uint32) * 2;
            if (Size < MinHeader)
            {
                LOG_ERROR("DecompressChunkedPackage: truncated header");
                return false;
            }

            auto ReadU32 = [&]() { uint32 V; Memory::Memcpy(&V, P + Off, sizeof(V)); Off += sizeof(V); return V; };
            auto ReadU64 = [&]() { uint64 V; Memory::Memcpy(&V, P + Off, sizeof(V)); Off += sizeof(V); return V; };

            const uint32 Magic   = ReadU32();
            const uint32 Version = ReadU32();

            if (Magic != kPackageChunkMagic || Version == 0 || Version > kPackageChunkVersion)
            {
                LOG_ERROR("DecompressChunkedPackage: bad header (magic {:#x}, version {})", Magic, Version);
                return false;
            }

            EPackageCodec Codec = EPackageCodec::Deflate;
            if (Version >= 2)
            {
                if (Size < MinHeader + static_cast<int64>(sizeof(uint32)))
                {
                    LOG_ERROR("DecompressChunkedPackage: truncated header");
                    return false;
                }

                const uint32 RawCodec = ReadU32();
                if (RawCodec > (uint32)EPackageCodec::Zstd)
                {
                    LOG_ERROR("DecompressChunkedPackage: unknown codec {}", RawCodec);
                    return false;
                }
                Codec = (EPackageCodec)RawCodec;
            }

            const uint64 Total     = ReadU64();
            const uint32 ChunkSize = ReadU32();
            const uint32 NumChunks = ReadU32();

            // The codecs trust the destination length, so a header whose chunks overshoot Total would write past Out.
            const uint64 ExpectedChunks = (ChunkSize == 0 || Total == 0) ? 1u : (Total + ChunkSize - 1) / ChunkSize;
            if (ChunkSize == 0 || ChunkSize > kMaxPackageChunkSize || NumChunks != ExpectedChunks || Total > static_cast<uint64>(TNumericLimits<int32>::Max()))
            {
                LOG_ERROR("DecompressChunkedPackage: inconsistent chunk layout ({} bytes in {} chunks of {})", Total, NumChunks, ChunkSize);
                return false;
            }

            if (Size < Off + static_cast<int64>(NumChunks) * static_cast<int64>(sizeof(uint32)))
            {
                LOG_ERROR("DecompressChunkedPackage: truncated size table");
                return false;
            }

            TVector<uint32> Sizes(NumChunks);
            TVector<int64> Offsets(NumChunks);
            int64 DataOff = Off + static_cast<int64>(NumChunks) * static_cast<int64>(sizeof(uint32));
            for (uint32 i = 0; i < NumChunks; ++i)
            {
                Sizes[i]   = ReadU32();
                Offsets[i] = DataOff;
                DataOff   += Sizes[i];
            }
            if (DataOff > Size)
            {
                LOG_ERROR("DecompressChunkedPackage: chunk data overruns file");
                return false;
            }

            Out.SetNum(static_cast<int32>(Total));

            // A single-chunk package stays inline to avoid a task hop on the registry-discovery path.
            TVector<uint8> ChunkOk(NumChunks, 1);

            auto InflateOne = [&](uint32 i)
            {
                const size_t OutStart = (size_t)i * ChunkSize;
                const size_t Expected = ((uint64)OutStart + ChunkSize <= Total) ? ChunkSize : (Total - OutStart);
                if (!DecompressChunk(Codec, P + Offsets[i], Sizes[i], Out.GetData() + OutStart, Expected))
                {
                    LOG_ERROR("DecompressChunkedPackage: chunk {} of {} failed to decompress", i, NumChunks);
                    ChunkOk[i] = 0;
                }
            };

            if (NumChunks <= 1)
            {
                InflateOne(0);
            }
            else
            {
                Jobs::ParallelFor(NumChunks, InflateOne, 1);
            }

            for (uint32 i = 0; i < NumChunks; ++i)
            {
                if (ChunkOk[i] == 0)
                {
                    Out.Reset();
                    return false;
                }
            }

            return true;
        }

        bool DecompressPackageBinary(const TVector<uint8>& Raw, TVector<uint8>& Out)
        {
            LUMINA_PROFILE_SCOPE();
            // A legacy stream starts with an uncompressed size that cannot collide with the magic.
            if (static_cast<size_t>(Raw.Num()) >= sizeof(uint32))
            {
                uint32 Magic;
                Memory::Memcpy(&Magic, Raw.GetData(), sizeof(Magic));
                if (Magic == kPackageChunkMagic)
                {
                    return DecompressChunkedPackage(Raw, Out);
                }
            }

            if (static_cast<size_t>(Raw.Num()) < sizeof(FCompressedPackageHeader))
            {
                LOG_ERROR("DecompressPackageBinary: file too small ({} bytes)", Raw.Num());
                return false;
            }

            FCompressedPackageHeader CHeader;
            Memory::Memcpy(&CHeader, Raw.GetData(), sizeof(CHeader));

            if (sizeof(FCompressedPackageHeader) + CHeader.CompressedSize != static_cast<size_t>(Raw.Num()))
            {
                LOG_ERROR("DecompressPackageBinary: size mismatch (header={}, file={})",
                    sizeof(FCompressedPackageHeader) + CHeader.CompressedSize, Raw.Num());
                return false;
            }

            if (CHeader.UncompressedSize > CHeader.CompressedSize * kMaxDeflateRatio + 1024)
            {
                LOG_ERROR("DecompressPackageBinary: header claims {} bytes from {} compressed", CHeader.UncompressedSize, CHeader.CompressedSize);
                return false;
            }

            Out.SetNum(IntCastChecked<int32>(CHeader.UncompressedSize));
            mz_ulong OutLen = (mz_ulong)CHeader.UncompressedSize;
            int Ret = mz_uncompress(Out.GetData(), &OutLen,
                Raw.GetData() + sizeof(FCompressedPackageHeader), (mz_ulong)CHeader.CompressedSize);

            if (Ret != MZ_OK || OutLen != CHeader.UncompressedSize)
            {
                LOG_ERROR("DecompressPackageBinary: decompress failed (ret={}, got={}, expected={})",
                    Ret, (uint64)OutLen, CHeader.UncompressedSize);
                Out.Reset();
                return false;
            }

            return true;
        }
    }

    namespace PackageInternal
    {
        enum class ELoadPhase : uint8
        {
            Serialize,
            PostLoad,
        };

        enum class EClaim : uint8
        {
            Owned,      // this thread runs the phase
            Done,       // the phase already ran, or finished while this thread waited
            Reentrant,  // this thread is already inside the phase, so the partial object is the answer
        };

        // Keyed by thread, which holds because every owner keeps an FTaskIsolation, so nothing unrelated nests on its thread.
        FMutex                           GClaimMutex;
        FConditionVariable               GClaimSignal;
        THashMap<const CObject*, uint64> GClaimOwners[2];

        thread_local int32 GLoadDepth = 0;

        struct FLoadDepthScope
        {
            FLoadDepthScope() { ++GLoadDepth; }
            ~FLoadDepthScope() { --GLoadDepth; }
            FLoadDepthScope(const FLoadDepthScope&) = delete;
            FLoadDepthScope& operator=(const FLoadDepthScope&) = delete;
        };

        EClaim ClaimPhase(CObject* Object, ELoadPhase Phase)
        {
            const uint64       ThisThread = Threading::GetThreadID();
            const EObjectFlags Pending    = Phase == ELoadPhase::Serialize ? OF_NeedsLoad : OF_NeedsPostLoad;
            THashMap<const CObject*, uint64>& Owners = GClaimOwners[static_cast<uint8>(Phase)];

            FUniqueLock Lock(GClaimMutex);
            for (;;)
            {
                if (const uint64* Owner = Owners.Find(Object))
                {
                    if (*Owner == ThisThread)
                    {
                        return EClaim::Reentrant;
                    }
                    GClaimSignal.Wait(Lock);
                    continue;
                }

                if (!Object->HasAnyFlag(Pending))
                {
                    return EClaim::Done;
                }

                Owners.TryAdd(Object, ThisThread);
                if (Phase == ELoadPhase::Serialize)
                {
                    Object->SetFlag(OF_Loading);
                }
                return EClaim::Owned;
            }
        }

        // Released on every path out, or a waiter would sit forever; the isolation is what keeps the thread key truthful.
        class FPhaseClaim
        {
        public:

            FPhaseClaim(CObject* InObject, ELoadPhase InPhase, EObjectFlags InClearOnRelease)
                : Object(InObject), Phase(InPhase), ClearOnRelease(InClearOnRelease)
            {
            }

            ~FPhaseClaim()
            {
                {
                    FScopeLock Lock(GClaimMutex);
                    Object->ClearFlags(ClearOnRelease);
                    GClaimOwners[static_cast<uint8>(Phase)].Remove(Object);
                }
                GClaimSignal.NotifyAll();
            }

            FPhaseClaim(const FPhaseClaim&) = delete;
            FPhaseClaim& operator=(const FPhaseClaim&) = delete;

        private:

            CObject*             Object;
            ELoadPhase           Phase;
            EObjectFlags         ClearOnRelease;
            Jobs::FTaskIsolation Isolation;
            FLoadDepthScope      Depth;
        };
    }

    using namespace PackageInternal;

    bool CPackage::ReadPackageFile(FStringView Path, TVector<uint8>& OutBinary, FBulkRegion* OutBulkRegion)
    {
        if (OutBulkRegion)
        {
            *OutBulkRegion = FBulkRegion{};
        }

        LUMINA_PROFILE_SCOPE();

        // A clamped read one byte past the limit returns a small package whole from a single open, so only a large one pays for a size query.
        TVector<uint8> RawBinary;
        {
            LUMINA_PROFILE_SECTION("Package File Read");
            if (!VFS::ReadFileRange(RawBinary, Path, 0, kWholeFileReadLimit + 1))
            {
                return false;
            }
        }

        if (static_cast<uint64>(RawBinary.Num()) <= kWholeFileReadLimit)
        {
            FBulkRegion Region;
            if (ParseBulkTrailer(RawBinary.GetData(), RawBinary.Num(), (uint64)RawBinary.Num(), Region))
            {
                // The bulk bytes and trailer are not part of the deflate stream, so trim to the container.
                RawBinary.SetNum(IntCastChecked<int32>(Region.FileOffset));
                if (OutBulkRegion)
                {
                    *OutBulkRegion = Region;
                }
            }

            return DecompressPackageBinary(RawBinary, OutBinary);
        }

        // A size below what was already read means the file vanished or is still being written.
        const int64 FileSize = VFS::Size(Path);
        if (FileSize < RawBinary.Num())
        {
            LOG_ERROR("ReadPackageFile: {} reports {} bytes after {} were read", Path, FileSize, RawBinary.Num());
            return false;
        }

        // A large file checks for a bulk region before reading anything big.
        TVector<uint8> Tail;
        if (!VFS::ReadFileRange(Tail, Path, FileSize - sizeof(FPackageBulkTrailer), sizeof(FPackageBulkTrailer)))
        {
            LOG_ERROR("ReadPackageFile: failed to read the trailer of {}", Path);
            return false;
        }

        int64       ContainerSize = FileSize;
        FBulkRegion Region;
        if (ParseBulkTrailer(Tail.GetData(), Tail.Num(), (uint64)FileSize, Region))
        {
            ContainerSize = Region.FileOffset;
            if (OutBulkRegion)
            {
                *OutBulkRegion = Region;
            }
        }

        if (!VFS::ReadFileRange(RawBinary, Path, 0, ContainerSize) || RawBinary.Num() != ContainerSize)
        {
            LOG_ERROR("ReadPackageFile: {} returned {} of {} container bytes", Path, RawBinary.Num(), ContainerSize);
            return false;
        }

        return DecompressPackageBinary(RawBinary, OutBinary);
    }

    bool CPackage::ReadNameTable(FArchive& Ar, const FPackageHeader& Header, FPackageNameTable& OutNames)
    {
        if (Header.Version < (int32)ELuminaEngineVersion::PACKAGE_NAME_TABLE)
        {
            return true;
        }

        if (Header.NameTableOffset <= 0 || Header.NameTableOffset > Ar.TotalSize())
        {
            LOG_ERROR("Package name table offset {} is outside a {}-byte container", Header.NameTableOffset, Ar.TotalSize());
            return false;
        }

        const int64 Resume = Ar.Tell();
        Ar.Seek(Header.NameTableOffset);
        OutNames.Serialize(Ar);
        Ar.Seek(Resume);

        return !Ar.HasError();
    }

    bool CPackage::IsReadableHeader(const FPackageHeader& Header, FStringView Path, int64 ContainerSize)
    {
        if (Header.Tag != PACKAGE_FILE_TAG)
        {
            LOG_ERROR("{} is not a valid Lumina package (tag mismatch)", Path);
            return false;
        }

        // Older files load fine since readers branch on the file version, but newer ones cannot be read.
        if (Header.Version > Global::GPackageFileLuminaVersion.FileVersion)
        {
            LOG_ERROR("{} was saved with engine version {} (current {}); cannot load files from a newer engine", Path, Header.Version, Global::GPackageFileLuminaVersion.FileVersion);
            return false;
        }

        // A table needs at least its count inside the container, and a zero thumbnail offset means none was written.
        auto InRange = [ContainerSize](int64 Offset) { return Offset >= 0 && Offset < ContainerSize; };
        if (!InRange(Header.ImportTableOffset) || !InRange(Header.ExportTableOffset) || !InRange(Header.ThumbnailDataOffset))
        {
            LOG_ERROR("{} has out-of-range header offsets (size={}, import={}, export={}, thumb={})",
                Path, ContainerSize, Header.ImportTableOffset, Header.ExportTableOffset, Header.ThumbnailDataOffset);
            return false;
        }

        return true;
    }

    namespace PackageInternal
    {
        bool ReadCheckedHeader(const TVector<uint8>& Binary, FStringView Path, FPackageHeader& OutHeader)
        {
            if (static_cast<size_t>(Binary.Num()) < sizeof(FPackageHeader))
            {
                LOG_ERROR("{} is too small to be a valid package", Path);
                return false;
            }

            FMemoryReader Reader(Binary);
            Reader << OutHeader;
            return CPackage::IsReadableHeader(OutHeader, Path, Binary.Num());
        }
    }

    bool CPackage::ReadPackageContainer(FStringView Path, TVector<uint8>& OutBinary, FPackageHeader& OutHeader, FBulkRegion* OutBulkRegion)
    {
        return ReadPackageFile(Path, OutBinary, OutBulkRegion) && ReadCheckedHeader(OutBinary, Path, OutHeader);
    }

    bool CPackage::DecodePackageFile(TVector<uint8>&& FileBytes, FStringView Path, TVector<uint8>& OutBinary, FPackageHeader& OutHeader)
    {
        // The bulk region and its trailer sit after the compressed container, so only the container is inflated.
        FBulkRegion Region;
        if (ParseBulkTrailer(FileBytes.GetData(), FileBytes.Num(), (uint64)FileBytes.Num(), Region))
        {
            FileBytes.SetNum(IntCastChecked<int32>(Region.FileOffset));
        }

        return DecompressPackageBinary(FileBytes, OutBinary) && ReadCheckedHeader(OutBinary, Path, OutHeader);
    }

    bool CPackage::ReadBulkData(const FBulkDataRef& Ref, TVector<uint8>& OutBytes, uint32 ExpectedGeneration) const
    {
        OutBytes.Reset();

        if (!Ref.IsValid())
        {
            return false;
        }

        // A save replaces the file and republishes the region in two steps; a read between them would pair old offsets with new bytes.
        for (int32 Attempt = 0; Attempt < 3; ++Attempt)
        {
            // Tracked explicitly rather than derived from the name, which mid-rename points at a missing file.
            FBulkRegion  Region;
            FFixedString Path;
            uint32       Generation = 0;
            {
                FScopeLock Lock(BulkMutex);
                Region     = BulkRegion;
                Path       = BulkSourcePath.IsEmpty() ? GetPackagePath() : BulkSourcePath;
                Generation = BulkGeneration;
            }

            // The caller captured this ref against an earlier layout, so it no longer names anything.
            if (ExpectedGeneration != 0 && Generation != ExpectedGeneration)
            {
                LOG_ERROR("ReadBulkData: {} was saved since this ref was taken, so the payload it named is gone", GetName());
                return false;
            }

            if (!Region.IsValid() || Ref.Offset < 0 || Ref.Size > Region.Size - Ref.Offset)
            {
                LOG_ERROR("ReadBulkData: ref (offset={}, size={}) is outside package {}'s bulk region (size={})",
                    Ref.Offset, Ref.Size, GetName(), Region.Size);
                return false;
            }

            if (!VFS::ReadFileRange(OutBytes, Path, (uint64)(Region.FileOffset + Ref.Offset), (uint64)Ref.Size))
            {
                LOG_ERROR("ReadBulkData: ranged read failed for {}", Path);
                OutBytes.Reset();
                return false;
            }

            // A short read means the file changed under us (re-saved, truncated); the payload is unusable.
            if (OutBytes.Num() != Ref.Size)
            {
                LOG_ERROR("ReadBulkData: short read for {} (wanted {}, got {})", Path, Ref.Size, OutBytes.Num());
                OutBytes.Reset();
                return false;
            }

            // Same size out of a different file is what nothing above can see, so the generation catches it.
            {
                FScopeLock Lock(BulkMutex);
                if (BulkGeneration == Generation)
                {
                    return true;
                }
            }

            OutBytes.Reset();
        }

        LOG_ERROR("ReadBulkData: {} kept being saved underneath the read", GetName());
        return false;
    }

    FObjectExport::FObjectExport(CObject* InObject)
    {
        ObjectGUID      = InObject->GetGUID();
        ObjectName      = InObject->GetName();
        ClassName       = InObject->GetClass()->GetName();
        ClassPackage    = InObject->GetClass()->GetPackage()->GetName();
        Offset          = 0;
        Size            = 0;
        Object          = InObject;
    }

    FObjectImport::FObjectImport(CObject* InObject)
    {
        ObjectGUID      = InObject->GetGUID();
        Object          = InObject;
    }

    bool IsEditorOnlyObject(const CObject* Object)
    {
        const CClass* Class = Object->GetClass();
        return Class != nullptr && Class->GetPackage() != nullptr && IsEditorTypePackage(Class->GetPackage()->GetName());
    }

    bool IsEditorTypePackage(const FName& PackageName)
    {
        if (PackageName == FName("/Types/Editor"))
        {
            return true;
        }

        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            for (const FPluginModuleDescriptor& Module : Plugin->GetDescriptor().Modules)
            {
                if (Module.Type != EPluginModuleType::Runtime && PackageName == FName(FString("/Types/") + Module.Name))
                {
                    return true;
                }
            }
        }
        return false;
    }

    CPackage::CPackage() = default;
    CPackage::~CPackage() = default;

    void CPackage::OnDestroy()
    {
        // The shutdown sweep frees everything anyway, and a walk of every object per package would stall it.
        if (Object::Internal::IsShuttingDown())
        {
            return;
        }

        ClearDirty();

        // Marked exports too, since one an editor holds after Unload would otherwise point at this package once it is freed.
        ForEachObject([this](CObjectBase* Object, int32)
        {
            if (Object->GetPackage() == this)
            {
                Object->ClearPackage();
            }
        });
    }

    void CPackage::ClearDirty()
    {
        TVector<TStrongObjectPtr<CObject>> Released;
        {
            FScopeLock Lock(UnsavedExportsMutex);
            bDirty.store(false, std::memory_order_release);
            Released = Move(UnsavedExports);
            UnsavedExports.Reset();
        }

        // Released outside the lock, since each release asks RetainUnsavedExport, which takes it.
        Released.Reset();
    }

    void CPackage::HoldUnsaved(CObject* Object)
    {
        FScopeLock Lock(UnsavedExportsMutex);
        UnsavedExports.Add(TStrongObjectPtr<CObject>(Object));
    }

    bool CPackage::RetainUnsavedExport(CObjectBase* Object)
    {
        // Checked before the package is touched, since a destroyed package's survivors are flagged or detached first.
        if (Object == nullptr || Object->HasAnyFlag(OF_MarkedDestroy | OF_Transient) || Object->LoaderIndex <= 0)
        {
            return false;
        }

        CPackage* Package = Object->GetPackage();
        if (Package == nullptr || Package->IsTransientPackage())
        {
            return false;
        }

        FScopeLock Lock(Package->UnsavedExportsMutex);
        if (!Package->bDirty.load(std::memory_order_acquire))
        {
            return false;
        }

        // Null when a destroy already claimed it, which then frees it as usual.
        TStrongObjectPtr<CObject> Kept(static_cast<CObject*>(Object));
        if (!Kept)
        {
            return false;
        }
        Package->UnsavedExports.Add(Move(Kept));
        return true;
    }

    bool CPackage::Rename(const FName& NewName, CPackage* NewPackage)
    {
        // FName::ToString returns by value, so bind to locals or the string views dangle.
        const FString NewNameStr = NewName.ToString();
        const FString OldNameStr = GetName().ToString();
        FStringView FileName = VFS::FileName(NewNameStr, true);
        FStringView OldFileName = VFS::FileName(OldNameStr, true);
        bool bFileNameDirty = FileName != OldFileName;

        if (bFileNameDirty)
        {
            // Use live object set, not ExportTable (cleared each save; stale weak ptrs otherwise).
            const FName OldFileNameAsFName(OldFileName);
            const FName NewFileNameAsFName(FileName);

            TVector<CObject*> PackageObjects;
            PackageObjects.Reserve(8);
            GetObjectsWithPackage(this, PackageObjects);

            for (CObject* Object : PackageObjects)
            {
                if (Object && Object->GetName() == OldFileNameAsFName)
                {
                    Object->Rename(NewFileNameAsFName, nullptr);
                }
            }

            for (FObjectExport& Export : ExportTable)
            {
                if (Export.ObjectName == OldFileNameAsFName)
                {
                    Export.ObjectName = NewFileNameAsFName;
                }
            }
        }

        return Super::Rename(NewName, NewPackage);
    }

    CPackage* CPackage::CreatePackage(FStringView Path)
    {
        // A folder path names no asset, and its object would save as a nameless .lasset that can never load again.
        if (VFS::FileName(Path, true).IsEmpty())
        {
            LOG_ERROR("CreatePackage: {} names a folder rather than an asset", Path);
            return nullptr;
        }

        FFixedString ObjectName = SanitizeObjectName(Path);
        if (CPackage* Existing = FindObject<CPackage>(ObjectName))
        {
            // A package whose load failed holds nothing, so the new asset takes it over.
            TVector<CObject*> Held;
            GetObjectsWithPackage(Existing, Held);
            ELoadState Failed = ELoadState::Failed;
            if (!Held.IsEmpty() || !Existing->LoadState.compare_exchange_strong(Failed, ELoadState::Loaded, std::memory_order_acq_rel))
            {
                LOG_ERROR("CreatePackage: package {} already exists", Path);
                return nullptr;
            }

            Existing->ImportTable.Reset();
            Existing->ExportTable.Reset();
            Existing->SetBulkSource(FBulkRegion{}, FStringView());
            {
                FScopeLock Lock(Existing->LoaderBytesMutex);
                Existing->LoaderBytes.reset();
                Existing->LoaderNames.reset();
            }
            Existing->MarkDirty();
            LOG_INFO("Created Package: \"{}\" over one that failed to load", Path);
            return Existing;
        }

        TStrongObjectPtr<CPackage> Package = NewObject<CPackage>(nullptr, ObjectName);
        Package->AddToRoot();

        // Everything it holds lives in memory, so a load of this path must not read a file that may not exist yet.
        Package->LoadState.store(ELoadState::Loaded, std::memory_order_release);

        LOG_INFO("Created Package: \"{}\"", Path);

        Package->MarkDirty();

        return Package.Get();
    }

    CPackage* CPackage::GetTransientPackage()
    {
        static CPackage* TransientPackage = nullptr;
        if (TransientPackage == nullptr)
        {
            TransientPackage = NewObjectUnowned<CPackage>(nullptr, "EngineTransient");
            TransientPackage->AddToRoot();
            TransientPackage->SetFlag(OF_Transient);
            TransientPackage->LoadState.store(ELoadState::Loaded, std::memory_order_release);
        }
        return TransientPackage;
    }

    bool CPackage::IsTransientPackage() const
    {
        return HasAnyFlag(OF_Transient);
    }
    
    bool CPackage::DestroyPackage(FStringView Path)
    {
        // If loaded, route through the live-reference replacement path.
        if (CPackage* Package = FindPackageByPath(Path))
        {
            return DestroyPackage(Package);
        }
        
        TVector<uint8> PackageBlob;
        FPackageHeader Header;
        if (!ReadPackageContainer(Path, PackageBlob, Header))
        {
            LOG_ERROR("Failed to load package file at path {}", Path);
            return false;
        }

        FPackageContainerReader Reader(PackageBlob);
        Reader.SetFileVersion(Header.Version);

        // the export table's names are slots, so the table has to be standing before it is read
        FPackageNameTable Names;
        if (!ReadNameTable(Reader, Header, Names))
        {
            LOG_ERROR("DestroyPackage: {} has an unreadable name table", Path);
            return false;
        }
        Reader.SetNameTable(&Names);

        Reader.Seek(Header.ExportTableOffset);

        TVector<FObjectExport> Exports;
        Reader << Exports;

        if (Reader.HasError())
        {
            LOG_ERROR("DestroyPackage: {} has a corrupt export table", Path);
            return false;
        }

        FName PackageFileName = VFS::FileName(Path, true);

        TOptional<FObjectExport> Export;
        for (const FObjectExport& E : Exports)
        {
            if (E.ObjectName == PackageFileName)
            {
                Export = E;
                break;
            }
        }

        // A file whose object does not carry its name can never load or register, so deleting it is the only way to be rid of it.
        if (!Export.IsSet())
        {
            LOG_WARN("DestroyPackage: {} holds no object named after its file, so the file is deleted as it is", Path);
        }

        OnPackageDestroyed.Broadcast(Path);
        if (Export.IsSet())
        {
            FAssetRegistry::Get().AssetDeleted(Export->ObjectGUID);
        }
        return VFS::Remove(Path);
    }
    
    bool CPackage::DestroyPackage(CPackage* PackageToDestroy)
    {
        if (PackageToDestroy == nullptr || PackageToDestroy->HasAnyFlag(OF_MarkedDestroy))
        {
            return false;
        }

        if (PackageToDestroy->IsTransientPackage())
        {
            LOG_ERROR("DestroyPackage: refusing to destroy the engine transient package");
            return false;
        }

        FFixedString PackagePath = PackageToDestroy->GetPackagePath();

        (void)PackageToDestroy->FullyLoad();

        FName PackageFileName = VFS::FileName(PackagePath, true);
        FGuid AssetGUID;
        for (const FObjectExport& Export : PackageToDestroy->ExportTable)
        {
            if (Export.ObjectName == PackageFileName)
            {
                AssetGUID = Export.ObjectGUID;
                break;
            }
        }

        // Synchronous so the asset browser updates immediately.
        OnPackageDestroyed.Broadcast(PackagePath);

        if (AssetGUID.IsValid())
        {
            FAssetRegistry::Get().AssetDeleted(AssetGUID);
        }

        if (VFS::Exists(PackagePath) && !VFS::Remove(PackagePath))
        {
            LOG_ERROR("DestroyPackage: failed to remove package file {}", PackagePath);
        }

        // A deleted package has nothing to save; clear dirty so it can't surface in save prompts.
        PackageToDestroy->ClearDirty();

        // A deleted asset is unreachable by identity even while its husk is torn down below.
        PackageToDestroy->SetFlag(OF_MarkedDestroy);

        // Synchronous teardown.
        {
            // A primary asset's destructor releases sibling exports, which would die mid-loop without the pin.
            TVector<TStrongObjectPtr<CObject>> PinnedExports;
            {
                TVector<CObject*> ExportObjects;
                ExportObjects.Reserve(20);
                GetObjectsWithPackage(PackageToDestroy, ExportObjects);

                PinnedExports.Reserve(ExportObjects.Num());
                for (CObject* ExportObject : ExportObjects)
                {
                    PinnedExports.Emplace(ExportObject);
                }
            }

            // Null every live reference to the exported assets across the whole object graph.
            for (const TStrongObjectPtr<CObject>& ExportObject : PinnedExports)
            {
                if (!ExportObject.IsValid() || ExportObject.Get() == PackageToDestroy)
                {
                    continue;
                }
                if (!ExportObject->IsAsset())
                {
                    continue;
                }

                FObjectReferenceReplacer Replacer(ExportObject.Get(), nullptr);
                Replacer.ApplyToAllObjects();
            }
        }

        PackageToDestroy->Unload();

        return true;
    }

    void CPackage::Unload()
    {
        // Flagged first, so a later load or create at this path makes a new package instead of finding this one.
        SetFlag(OF_MarkedDestroy);

        // Unloading abandons unsaved edits, and an export kept for the save would survive the destroy below.
        ClearDirty();

        // Gathered now rather than earlier, since a caller's reference sweep may have freed objects an older list held.
        TVector<CObject*> SurvivingExports;
        SurvivingExports.Reserve(20);
        GetObjectsWithPackage(this, SurvivingExports);

        // A no-op for any still held by a non-reflected strong ref, such as an open editor.
        for (CObject* ExportObject : SurvivingExports)
        {
            if (ExportObject == nullptr || ExportObject == this)
            {
                continue;
            }
            if (ExportObject->HasAnyFlag(OF_MarkedDestroy))
            {
                continue;
            }

            // Flagged first, so one a holder keeps alive can no longer be found by name and reused by a recreate at this path.
            ExportObject->SetFlag(OF_MarkedDestroy);
            ExportObject->DestroyIfUnreferenced();
        }

        ExportTable.Reset();
        ImportTable.Reset();

        // The root set holds the package's last strong reference, so unrooting is what destroys it.
        RemoveFromRoot();
    }

    CPackage* CPackage::FindPackageByPath(FStringView Path)
    {
        FFixedString ObjectName = SanitizeObjectName(Path);
        return FindObject<CPackage>(ObjectName);
    }

    bool CPackage::RenamePackage(FStringView OldPath, FStringView NewPath)
    {
        if (OldPath == NewPath)
        {
            return true;
        }

        if (VFS::Exists(NewPath))
        {
            LOG_ERROR("RenamePackage: destination already exists: {}", NewPath);
            return false;
        }

        if (!VFS::Exists(OldPath))
        {
            LOG_ERROR("RenamePackage: source does not exist: {}", OldPath);
            return false;
        }

        FFixedString OldObjectName = SanitizeObjectName(OldPath);
        FFixedString NewObjectName = SanitizeObjectName(NewPath);

        // In-place export-table patching is unsafe, since an FName length prefix shifts offsets.
        CPackage* Package = FindObject<CPackage>(OldObjectName);
        if (Package == nullptr)
        {
            Package = LoadPackage(OldPath);
            if (Package == nullptr)
            {
                LOG_ERROR("RenamePackage: failed to load {} for rename", OldPath);
                return false;
            }
        }

        FName SavedName = Package->GetName();

        if (!Package->Rename(NewObjectName, nullptr))
        {
            LOG_ERROR("RenamePackage: in-memory rename failed for {}", OldPath);
            return false;
        }

        // The file still sits at OldPath, which is what lets PreSave pull streamed payloads back off disk.
        if (!SavePackage(Package, NewPath))
        {
            LOG_ERROR("RenamePackage: atomic save to {} failed; rolling back in-memory rename", NewPath);
            Package->Rename(SavedName, nullptr);
            return false;
        }

        // Stale duplicate on remove failure is preferable to data loss.
        if (VFS::Exists(OldPath) && !VFS::Remove(OldPath))
        {
            LOG_ERROR("RenamePackage: failed to remove old file {} (new file at {} is intact)", OldPath, NewPath);
        }
        return true;
    }

    void CPackage::OnPackageMovedExternally(FStringView OldPath, FStringView NewPath)
    {
        // A parent-directory rename already moved the file, so only in-memory identity updates.
        if (OldPath == NewPath)
        {
            return;
        }

        FFixedString OldObjectName = SanitizeObjectName(OldPath);
        if (CPackage* Package = FindObject<CPackage>(OldObjectName))
        {
            FFixedString NewObjectName = SanitizeObjectName(NewPath);
            Package->Rename(NewObjectName, nullptr);

            // The bytes really did move, so follow them or every later streamed read hits a missing path.
            FBulkRegion ExistingRegion;
            if (!Package->GetBulkSource(&ExistingRegion).IsEmpty())
            {
                Package->SetBulkSource(ExistingRegion, NewPath);
            }
        }
    }

    CPackage* CPackage::LoadPackage(FStringView Path)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("Package Load");
        
        FFixedString ObjectName = SanitizeObjectName(Path);
        
        // Only loads of the same package must agree on one object, so the lock is picked by name and different packages never wait.
        static FMutex FindOrCreateMutexes[64];
        CPackage* Package = nullptr;
        {
            LUMINA_PROFILE_SECTION("Find Or Create Package");
            FScopeLock Lock(FindOrCreateMutexes[(GetTypeHash(FName(ObjectName)) * 0x9E3779B97F4A7C15ull) >> 58]);
            Package = FindObject<CPackage>(ObjectName);
            
            if (Package == nullptr)
            {
                Package = NewObjectUnowned<CPackage>(nullptr, ObjectName);
            }
        }
        
        const uint64 RequestStart = PlatformTime::Cycles();

        ELoadState Expected = ELoadState::Unloaded;
        bool bIsLoaderThread = Package->LoadState.compare_exchange_strong(
            Expected,
            ELoadState::Loading,
            std::memory_order_acquire,
            std::memory_order_acquire);

        // A failed load is tried again, since the file may have been written or repaired since.
        if (!bIsLoaderThread && Expected == ELoadState::Failed)
        {
            bIsLoaderThread = Package->LoadState.compare_exchange_strong(
                Expected,
                ELoadState::Loading,
                std::memory_order_acquire,
                std::memory_order_acquire);
        }

        if (!bIsLoaderThread)
        {
            // Distinguished before the spin, since an already-loaded package never enters it.
            const bool bJoinedInFlight = Expected == ELoadState::Loading;

            if (bJoinedInFlight)
            {
                ELoadState State;
                while ((State = Package->LoadState.load(std::memory_order_acquire)) == ELoadState::Loading)
                {
                    std::atomic_wait(&Package->LoadState, State);
                }
                Expected = State;
            }

#if USING(WITH_EDITOR)
            FAssetLoadRecord Entry;
            Entry.Name        = Package->GetName();
            Entry.Source      = EAssetLoadSource::Package;
            Entry.DurationMs  = PlatformTime::ToMilliseconds(PlatformTime::Cycles() - RequestStart);
            Entry.CompletedAt = PlatformTime::Seconds();
            Entry.ThreadId    = (uint32)Threading::GetThreadID();
            Entry.Outcome     = (Expected != ELoadState::Loaded) ? EAssetLoadOutcome::Failed
                              : bJoinedInFlight ? EAssetLoadOutcome::Joined
                              : EAssetLoadOutcome::AlreadyResident;
            FAssetLoadTracker::Get().Record(Entry);
#endif

            return (Expected == ELoadState::Loaded) ? Package : nullptr;
        }
        
        
        // A task joining this in-flight load would block forever if a nested wait here ran it on this thread.
        Jobs::FTaskIsolation Isolation;

        bool bSuccess = false;
        const uint64 Start = RequestStart;

        TVector<uint8> FileBinary;
        FBulkRegion    LoadedBulkRegion;
        bool bRead;
        {
            LUMINA_PROFILE_SECTION("Read Package File");
            bRead = ReadPackageFile(Path, FileBinary, &LoadedBulkRegion);
        }
        if (bRead)
        {
            Package->SetBulkSource(LoadedBulkRegion, Path);

            TSharedPtr<FPackageFileBytes> Bytes;
            {
                LUMINA_PROFILE_SECTION("Create Package Loader");
                Bytes = Package->CreateLoader(Move(FileBinary));
            }

            FPackageLoader Reader(Bytes, Package);

            FPackageHeader PackageHeader;
            Reader << PackageHeader;

            // both tables below name things through slots, so the table they index is read first
            TSharedPtr<FPackageNameTable> Names = MakeShared<FPackageNameTable>();

            if (!IsReadableHeader(PackageHeader, Path, Reader.TotalSize()))
            {
                // It logged why, and the failed state below is what refuses the load.
            }
            else if (!ReadNameTable(Reader, PackageHeader, *Names))
            {
                LOG_ERROR("LoadPackage: {} has an unreadable name table", Path);
            }
            else
            {
                // Kept on the package so every later reader over these bytes branches for migration the same way.
                Reader.SetFileVersion(PackageHeader.Version);
                {
                    FScopeLock NamesLock(Package->LoaderBytesMutex);
                    Package->LoaderFileVersion = PackageHeader.Version;
                    Package->LoaderNames       = Names;
                }
                Reader.SetNameTable(Names);

                Reader.Seek(PackageHeader.ImportTableOffset);
                Reader << Package->ImportTable;

                Reader.Seek(PackageHeader.ExportTableOffset);
                Reader << Package->ExportTable;

                // A table cut short by truncation would hand out exports whose data is not there.
                bSuccess = !Reader.HasError();
                if (!bSuccess)
                {
                    LOG_ERROR("LoadPackage: {} has a corrupt import or export table", Path);
                    Package->ImportTable.Reset();
                    Package->ExportTable.Reset();
                }
            }

            if (bSuccess)
            {
#if USING(WITH_EDITOR)
                // Non-editor saves encode no thumbnail (offset == 0).
                if (PackageHeader.ThumbnailDataOffset != 0)
                {
                    int64 SizeBefore = Reader.Tell();
                    LUMINA_PROFILE_SECTION("Read Package Thumbnail");
                    Reader.Seek(PackageHeader.ThumbnailDataOffset);
                    Package->GetPackageThumbnail()->Serialize(Reader);
                    Reader.Seek(SizeBefore);
                }
#endif

                const double DurationMs = PlatformTime::ToMilliseconds(PlatformTime::Cycles() - Start);

                if (DurationMs >= kSlowPackageLoadMs)
                {
                    LOG_INFO("Slow package load: \"{}\" - ( [{}] Exports | [{}] Imports | [{}] Bytes | [{}] ms | Thread: [{}])", Package->GetName(), Package->ExportTable.Num(), Package->ImportTable.Num(), Bytes->Size, DurationMs, Threading::GetThreadID());
                }
                else
                {
                    LOG_TRACE("Loaded Package: \"{}\" - ( [{}] Exports | [{}] Imports | [{}] Bytes | [{}] ms | Thread: [{}])", Package->GetName(), Package->ExportTable.Num(), Package->ImportTable.Num(), Bytes->Size, DurationMs, Threading::GetThreadID());
                }

#if USING(WITH_EDITOR)
                FAssetLoadRecord Entry;
                Entry.Name        = Package->GetName();
                Entry.Source      = EAssetLoadSource::Package;
                Entry.Outcome     = EAssetLoadOutcome::Loaded;
                Entry.DurationMs  = DurationMs;
                Entry.CompletedAt = PlatformTime::Seconds();
                Entry.Bytes       = Bytes->Size;
                Entry.Exports     = (uint32)Package->ExportTable.Num();
                Entry.Imports     = (uint32)Package->ImportTable.Num();
                Entry.ThreadId    = (uint32)Threading::GetThreadID();
                FAssetLoadTracker::Get().Record(Entry);
#endif
            }
        }
        
        Package->LoadState.store(bSuccess ? ELoadState::Loaded : ELoadState::Failed, std::memory_order_release);
        
        std::atomic_notify_all(&Package->LoadState);

        Package->AddToRoot();
        return bSuccess ? Package : nullptr;
    }

    namespace
    {
        // test only, see SetForcedPackageSaveVersion
        int32 GForcedSaveVersion = 0;
    }

    void SetForcedPackageSaveVersion(int32 Version)
    {
        GForcedSaveVersion = Version;
    }

    void SetForcedPackageCodec(int32 Codec, int32 Level)
    {
        GForcedCodec = Codec;
        GForcedLevel = Level;
    }

    namespace
    {
        // Clears then repopulates the export and import tables, so the caller fully loads the package first and keeps the old layout to restore.
        bool BuildPackageBytes(CPackage* Package, bool bCooking,
                               TVector<uint8>& OutUncompressed,
                               TVector<uint8>& OutCompressed,
                               CPackage::FBulkRegion& OutBulkRegion,
                               const TFunction<bool(const CObject*)>& ExcludeExport = {})
        {
            Package->ExportTable.Reset();
            Package->ImportTable.Reset();

            FPackageSaver Writer(OutUncompressed, Package);
            if (bCooking)
            {
                Writer.SetFlag(EArchiverFlags::Cooking);
            }
            if (Package->IsBulkPassthrough())
            {
                Writer.SetFlag(EArchiverFlags::BulkPassthrough);
            }

            FPackageHeader Header;
            Header.Tag = PACKAGE_FILE_TAG;
            Header.Version = (GForcedSaveVersion != 0) ? GForcedSaveVersion : Global::GPackageFileLuminaVersion.FileVersion;

            // every encoding the writer branches on comes off this, so it has to agree with the header
            Writer.SetFileVersion(Header.Version);

            Writer.Seek(sizeof(FPackageHeader));

            FSaveContext SaveContext(Package);
            if (bCooking)
            {
                SaveContext.ExcludeExport = ExcludeExport;
                Writer.SetSavedExports(&SaveContext.SeenExports);
            }
            Package->BuildSaveContext(SaveContext);

            Package->WriteExports(Writer, Header, SaveContext);
            Package->WriteImports(Writer, Header, SaveContext);

            Header.ImportCount = Package->ImportTable.Num();
            Header.ExportCount = Package->ExportTable.Num();

            // Cook output never carries thumbnails, they're editor-only.
            Header.ThumbnailDataOffset = 0;
#if USING(WITH_EDITOR)
            if (!bCooking)
            {
                Header.ThumbnailDataOffset = Writer.Tell();
                Package->GetPackageThumbnail()->Serialize(Writer);
            }
#endif

            // last, because every name above had to be seen before the table could be written
            if (Header.Version >= (int32)ELuminaEngineVersion::PACKAGE_NAME_TABLE)
            {
                Header.NameTableOffset = Writer.Tell();
                Writer.SerializeNameTable();
            }

            Writer.Seek(0);
            Writer << Header;

            if (!CompressPackageBinary(OutUncompressed, OutCompressed, bCooking ? kZstdLevelCook : kZstdLevelSave))
            {
                return false;
            }

            // The bytes come off the source file, so the caller appends the region and trailer itself.
            if (Package->IsBulkPassthrough())
            {
                OutBulkRegion.FileOffset = OutCompressed.Num();
                OutBulkRegion.Size       = Package->GetBulkRegion().Size;
                return true;
            }

            // A package with no bulk data stays byte-identical to what the old saver produced.
            const TVector<uint8>& BulkBytes = Writer.GetBulkBytes();
            OutBulkRegion = CPackage::FBulkRegion{};

            if (!BulkBytes.IsEmpty())
            {
                FPackageBulkTrailer Trailer;
                Trailer.Magic      = kBulkTrailerMagic;
                Trailer.Version    = kBulkTrailerVersion;
                Trailer.BulkOffset = (uint64)OutCompressed.Num();
                Trailer.BulkSize   = (uint64)BulkBytes.Num();

                const int32 ContainerSize = OutCompressed.Num();
                OutCompressed.SetNum(ContainerSize + BulkBytes.Num() + sizeof(FPackageBulkTrailer));

                Memory::Memcpy(OutCompressed.GetData() + ContainerSize, BulkBytes.GetData(), BulkBytes.Num());
                Memory::Memcpy(OutCompressed.GetData() + ContainerSize + BulkBytes.Num(), &Trailer, sizeof(Trailer));

                OutBulkRegion.FileOffset = (int64)Trailer.BulkOffset;
                OutBulkRegion.Size       = (int64)Trailer.BulkSize;
            }

            return true;
        }
    }

    CPackage::FLayoutSnapshot CPackage::SnapshotLayout() const
    {
        return FLayoutSnapshot{ ImportTable, ExportTable };
    }

    void CPackage::RestoreLayout(FLayoutSnapshot&& Snapshot)
    {
        // An object only the discarded layout numbered has no export in the restored one.
        for (const FObjectExport& Export : ExportTable)
        {
            if (CObject* Object = Export.Object.Get())
            {
                Object->LoaderIndex = 0;
            }
        }

        ImportTable = Move(Snapshot.Imports);
        ExportTable = Move(Snapshot.Exports);
        for (int32 i = 0; i < ExportTable.Num(); ++i)
        {
            if (CObject* Object = ExportTable[i].Object.Get())
            {
                Object->LoaderIndex = FObjectPackageIndex::FromExport(i).GetRaw();
            }
        }
        ResidentExportScan.store(0, std::memory_order_relaxed);
    }

    bool CPackage::SavePackage(CPackage* Package, FStringView Path)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("Package Save");

        ASSERT(Package != nullptr);

        if (Package->IsTransientPackage())
        {
            LOG_ERROR("SavePackage: refusing to save the engine transient package to {}", Path);
            return false;
        }

        TVector<uint8> FileBinary;
        TVector<uint8> DiskBinary;
        FBulkRegion    NewBulkRegion;

        // Every export resident first, so the snapshot names the objects a failed save hands the old layout back to.
        (void)Package->FullyLoad();
        FLayoutSnapshot Previous = Package->SnapshotLayout();

        // Region-relative offsets make the copy legal, and a dirty package may not match what is on disk.
        const bool bSplice = Package->CanSpliceBulkRegion();

        Package->bBulkDataUnresolved = false;
        Package->bBulkPassthrough    = bSplice;

        const bool bBuilt = BuildPackageBytes(Package, /*bCooking*/ false, FileBinary, DiskBinary, NewBulkRegion);

        Package->bBulkPassthrough = false;

        if (!bBuilt)
        {
            Package->RestoreLayout(Move(Previous));
            LOG_ERROR("Failed to compress package: {}", Path);
            return false;
        }

        // The container describes a layout the source bytes lack, so it must never be written alone.
        if (bSplice)
        {
            // The region streams straight out of the source file, with the locating trailer on the end.
            FPackageBulkTrailer Trailer;
            Trailer.Magic      = kBulkTrailerMagic;
            Trailer.Version    = kBulkTrailerVersion;
            Trailer.BulkOffset = (uint64)NewBulkRegion.FileOffset;
            Trailer.BulkSize   = (uint64)NewBulkRegion.Size;

            const TSpan<const uint8> TrailerBytes(reinterpret_cast<const uint8*>(&Trailer), sizeof(Trailer));

            FBulkRegion SourceRegion;
            const FFixedString SourcePath = Package->GetBulkSource(&SourceRegion);

            const bool bSpliced = !Package->bBulkDataUnresolved
                && VFS::AtomicWriteFileSpliced(Path, DiskBinary, SourcePath,
                                               (uint64)SourceRegion.FileOffset,
                                               (uint64)SourceRegion.Size, TrailerBytes);

            if (bSpliced)
            {
                // The spliced region is byte-identical, so an in-flight read gets the same answer either way.
                Package->SetBulkSource(NewBulkRegion, Path);

                Package->CreateLoader(Move(FileBinary));
                Package->ConditionalDropLoader();

                LOG_INFO("Saved Package: \"{}\" - ( [{}] Exports | [{}] Imports | [{:.2f}] KiB container + "
                         "[{:.2f}] KiB bulk spliced from disk )",
                    Package->GetName(),
                    Package->ExportTable.Num(),
                    Package->ImportTable.Num(),
                    static_cast<double>(DiskBinary.Num()) / 1024.0,
                    static_cast<double>(NewBulkRegion.Size) / 1024.0);

                Package->ClearDirty();
                return true;
            }

            // The splice is all-or-nothing, so the rebuild runs from scratch and needs nothing from the source.
            LOG_WARN("SavePackage: cannot splice the bulk region into {} ({}); rebuilding it from memory, "
                     "which reads every streamed payload back in first.", Path,
                     Package->bBulkDataUnresolved ? "an export could not produce a payload the copy would carry"
                                                  : "the file copy failed");

            DiskBinary.Reset();
            FileBinary.Reset();
            NewBulkRegion = FBulkRegion{};

            Package->bBulkDataUnresolved = false;
            if (!BuildPackageBytes(Package, /*bCooking*/ false, FileBinary, DiskBinary, NewBulkRegion))
            {
                Package->RestoreLayout(Move(Previous));
                LOG_ERROR("Failed to compress package: {}", Path);
                return false;
            }
        }

        // Writing these would destroy data still intact on disk, and nothing later could undo it.
        if (Package->bBulkDataUnresolved)
        {
            Package->bBulkDataUnresolved = false;
            Package->RestoreLayout(Move(Previous));
            LOG_ERROR("SavePackage: refusing to write {} -- an export's bulk data could not be read back and "
                      "would be saved as empty. The file on disk is unchanged; see the errors above for "
                      "which payload failed.", Path);
            return false;
        }

        if (!VFS::AtomicWriteFile(Path, DiskBinary))
        {
            // The atomic write failed, so disk is unchanged and the package stays dirty for retry.
            Package->RestoreLayout(Move(Previous));
            LOG_ERROR("Failed to save package: {}", Path);
            return false;
        }

        // Every ref an export just serialized is relative to THIS region, and the path moves with it.
        Package->SetBulkSource(NewBulkRegion, Path);

        // Dropped again when the save left every export resident, since the bytes are then dead weight.
        const int64 UncompressedBytes = FileBinary.Num();
        Package->CreateLoader(Move(FileBinary));
        Package->ConditionalDropLoader();

        LOG_INFO("Saved Package: \"{}\" - ( [{}] Exports | [{}] Imports | [{:.2f}] KiB on disk, [{:.2f}] KiB uncompressed)",
            Package->GetName(),
            Package->ExportTable.Num(),
            Package->ImportTable.Num(),
            static_cast<double>(DiskBinary.Num()) / 1024.0,
            static_cast<double>(UncompressedBytes) / 1024.0);

        Package->ClearDirty();

        return true;
    }

    bool CPackage::SavePackageForCook(CPackage* Package, TVector<uint8>& OutCompressed, const TFunction<bool(const CObject*)>& ExcludeExport)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_MEMORY_SCOPE("Package Save");

        ASSERT(Package != nullptr);

        if (Package->IsTransientPackage())
        {
            return false;
        }

        // The region and trailer are part of those bytes, so cooked packages stream like loose ones.
        TVector<uint8> FileBinary;
        FBulkRegion    CookedBulkRegion;

        // The cooked tables describe bytes this package never holds, so an export reloaded later must still find its editor layout.
        (void)Package->FullyLoad();
        FLayoutSnapshot EditorLayout = Package->SnapshotLayout();

        Package->bBulkDataUnresolved = false;
        const bool bBuilt = BuildPackageBytes(Package, /*bCooking*/ true, FileBinary, OutCompressed, CookedBulkRegion, ExcludeExport);
        Package->RestoreLayout(Move(EditorLayout));
        if (!bBuilt)
        {
            return false;
        }

        // Shipping an emptied payload is a texture the packaged game can never get its mips for.
        if (Package->bBulkDataUnresolved)
        {
            Package->bBulkDataUnresolved = false;
            LOG_ERROR("SavePackageForCook: {} has bulk data that could not be read back; refusing to cook a "
                      "package with the payload emptied out.", Package->GetName());
            OutCompressed.Reset();
            return false;
        }

        return true;
    }

    bool CPackage::StripPackageForCook(FStringView Path, TVector<uint8>& OutCompressed)
    {
        LUMINA_PROFILE_SCOPE();

        TVector<uint8> Binary;
        FBulkRegion    Bulk;
        FPackageHeader Header{};
        if (!ReadPackageContainer(Path, Binary, Header, &Bulk) || Bulk.Size > 0)
        {
            return false;
        }

        // A save from this engine is what a load and resave would write, apart from the thumbnail.
        const int64 FileSize = Binary.Num();
        if (Header.Version != Global::GPackageFileLuminaVersion.FileVersion || Header.ExportCount != 1
            || Header.NameTableOffset <= 0 || Header.NameTableOffset > FileSize)
        {
            return false;
        }

        // The thumbnail sits between the import table and the name table, which is always last.
        if (Header.ThumbnailDataOffset != 0)
        {
            if (Header.ThumbnailDataOffset < Header.ImportTableOffset || Header.NameTableOffset < Header.ThumbnailDataOffset)
            {
                return false;
            }

            const int64 ThumbnailSize = Header.NameTableOffset - Header.ThumbnailDataOffset;
            Binary.RemoveAt(static_cast<int32>(Header.ThumbnailDataOffset), static_cast<int32>(ThumbnailSize));
            Header.NameTableOffset    -= ThumbnailSize;
            Header.ThumbnailDataOffset = 0;

            TVector<uint8> HeaderBytes;
            FMemoryWriter Writer(HeaderBytes);
            Writer << Header;
            Memory::Memcpy(Binary.GetData(), HeaderBytes.GetData(), HeaderBytes.Num());
        }

        return CompressPackageBinary(Binary, OutCompressed, kZstdLevelCook);
    }

    TSharedPtr<FPackageFileBytes> CPackage::CreateLoader(TVector<uint8>&& FileBinary)
    {
        TSharedPtr<FPackageFileBytes> NewBytes = MakeShared<FPackageFileBytes>(Move(FileBinary));

        // Publication only; a reader already walking the old bytes keeps them alive through its own reference.
        FScopeLock Lock(LoaderBytesMutex);
        LoaderBytes = NewBytes;

        // These bytes may be a different layout, so which exports are resident is asked again from the start.
        ResidentExportScan.store(0, std::memory_order_relaxed);

        // whatever version the save stamped, overwritten by a caller that parsed an older header
        LoaderFileVersion = (GForcedSaveVersion != 0) ? GForcedSaveVersion : Global::GPackageFileLuminaVersion.FileVersion;

        // these bytes carry their own table, a reader still on the old ones keeps it through its reference
        LoaderNames.reset();
        return NewBytes;
    }

    TSharedPtr<FPackageFileBytes> CPackage::AcquireLoaderBytes(int32& OutFileVersion, TSharedPtr<const FPackageNameTable>& OutNames)
    {
        TSharedPtr<FPackageFileBytes> Bytes;
        {
            FScopeLock Lock(LoaderBytesMutex);
            // a save republishes the bytes and drops the table with them, so resident bytes alone are not enough
            if (LoaderBytes && LoaderNames)
            {
                OutFileVersion = LoaderFileVersion;
                OutNames       = LoaderNames;
                return LoaderBytes;
            }
            Bytes = LoaderBytes;
        }

        // Mid-rename the name points at a file not yet written, so resolving through it would fail.
        const FFixedString BulkPath = GetBulkSource();
        const FFixedString Path = BulkPath.IsEmpty() ? GetPackagePath() : BulkPath;

        if (!Bytes)
        {
            if (IsTransientPackage() || !VFS::Exists(Path))
            {
                return nullptr;
            }

            TVector<uint8> FileBinary;
            FBulkRegion    ReopenedRegion;
            if (!ReadPackageFile(Path, FileBinary, &ReopenedRegion))
            {
                LOG_ERROR("AcquireLoaderBytes: failed to re-read package file {}", Path);
                return nullptr;
            }

            SetBulkSource(ReopenedRegion, Path);
            Bytes = CreateLoader(Move(FileBinary));
        }

        FPackageLoader Reader(Bytes, this);

        FPackageHeader Header;
        Reader << Header;
        Reader.SetFileVersion(Header.Version);

        // The file can change on disk after the first load, and a newer engine's bytes would misparse against this export table.
        TSharedPtr<FPackageNameTable> Names = MakeShared<FPackageNameTable>();
        if (!IsReadableHeader(Header, Path, Reader.TotalSize()) || !ReadNameTable(Reader, Header, *Names))
        {
            FScopeLock Lock(LoaderBytesMutex);
            if (LoaderBytes == Bytes)
            {
                LoaderBytes.reset();
                LoaderNames.reset();
            }
            return nullptr;
        }

        OutFileVersion = Header.Version;
        OutNames       = Names;

        // Published only while these are still the resident bytes, so a table never pairs with a later save's or a reopened file's bytes.
        FScopeLock Lock(LoaderBytesMutex);
        if (LoaderBytes == Bytes)
        {
            LoaderFileVersion = Header.Version;
            LoaderNames       = Move(Names);
        }
        return Bytes;
    }

    void CPackage::SetBulkSource(const FBulkRegion& Region, FStringView Path)
    {
        FScopeLock Lock(BulkMutex);
        BulkRegion = Region;
        BulkSourcePath = FStringView(Path.GetData(), Path.Len());

        // Every ref taken against the old layout is now stale, and a reader mid-flight has to notice.
        ++BulkGeneration;
    }

    uint32 CPackage::GetBulkGeneration() const
    {
        FScopeLock Lock(BulkMutex);
        return BulkGeneration;
    }

    FFixedString CPackage::GetBulkSource(FBulkRegion* OutRegion) const
    {
        FScopeLock Lock(BulkMutex);
        if (OutRegion)
        {
            *OutRegion = BulkRegion;
        }
        return BulkSourcePath;
    }

    bool CPackage::CanSpliceBulkRegion() const
    {
        // Read through the lock because another thread's save or load can be mid SetBulkSource.
        FBulkRegion Region;
        const FFixedString SourcePath = GetBulkSource(&Region);
        return !IsDirty()
            && Region.IsValid()
            && !SourcePath.IsEmpty()
            && VFS::Exists(SourcePath);
    }

    void CPackage::ConditionalDropLoader()
    {
        {
            FScopeLock Lock(LoaderBytesMutex);
            if (!LoaderBytes)
            {
                return;
            }
        }

        // A null export pointer is treated conservatively, so bytes are reclaimed only when fully resident.
        int32 Scan = ResidentExportScan.load(std::memory_order_relaxed);
        for (; Scan < ExportTable.Num(); ++Scan)
        {
            const CObject* Obj = ExportTable[Scan].Object.Get();
            if (Obj == nullptr || Obj->HasAnyFlag(OF_NeedsLoad))
            {
                ResidentExportScan.store(Scan, std::memory_order_relaxed);
                return;
            }
        }

        // A reader still walking these bytes holds its own reference, so this only drops the cache.
        FScopeLock Lock(LoaderBytesMutex);
        LoaderBytes.reset();
    }

    void CPackage::BuildSaveContext(FSaveContext& Context)
    {
        TVector<CObject*> ExportObjects;
        ExportObjects.Reserve(20);
        GetObjectsWithPackage(this, ExportObjects);

        FSaveReferenceBuilderArchive Builder(&Context);
        for (CObject* Object : ExportObjects)
        {
            Builder << Object;
        }
    }

    void CPackage::WriteImports(FPackageSaver& Ar, FPackageHeader& Header, FSaveContext& SaveContext)
    {
        // Pulls the import order from the saver's map so on-disk indices match what was emitted.
        Ar.PopulateImportTable(ImportTable);

        Header.ImportTableOffset = Ar.Tell();
        Ar << ImportTable;
    }

    void CPackage::WriteExports(FPackageSaver& Ar, FPackageHeader& Header, FSaveContext& SaveContext)
    {
        Header.ObjectDataOffset = Ar.Tell();

        for (CObject* Export : SaveContext.Exports)
        {
            Export->LoaderIndex = FObjectPackageIndex::FromExport(ExportTable.Num()).GetRaw();
            ExportTable.Emplace(Export);
        }

        for (FObjectExport& Export : ExportTable)
        {
            ASSERT(Export.Object.Get() != nullptr);

            // PreSave can pull payloads off disk, and that must not land between the offset and the data.
            Export.Object.Get()->PreSave();

            Export.Offset = Ar.Tell();

            Ar.SetEditorOnlyReferences(IsEditorOnlyObject(Export.Object.Get()));
            Export.Object.Get()->Serialize(Ar);
            Ar.SetEditorOnlyReferences(false);
            
            Export.Size = Ar.Tell() - Export.Offset;
            
        }
        
        Header.ExportTableOffset = Ar.Tell();
        Ar << ExportTable;
    }

    void CPackage::SerializeObject(CObject* Object, FLoadRequest& Request)
    {
        LUMINA_PROFILE_SCOPE();
        if (!Object || !Object->HasAnyFlag(OF_NeedsLoad))
        {
            return;
        }

        CPackage* ObjectPackage = Object->GetPackage();
        if (ObjectPackage != this)
        {
            ObjectPackage->SerializeObject(Object, Request);
            return;
        }

        // Whoever claims it reads it; others wait, and a load re-entering its own object takes the partial one, resolving cycles.
        if (ClaimPhase(Object, ELoadPhase::Serialize) != EClaim::Owned)
        {
            return;
        }
        FPhaseClaim Claim(Object, ELoadPhase::Serialize, OF_None);

        int32 FoundLoaderIndex = FObjectPackageIndex(Object->LoaderIndex).GetArrayIndex();

        if (FoundLoaderIndex < 0 || Cmp::GreaterEqual(FoundLoaderIndex, ExportTable.Num()))
        {
            LOG_ERROR("Invalid loader index {} for object {}", FoundLoaderIndex, Object->GetName());
            Object->ClearFlags(OF_Loading);
            return;
        }

        FObjectExport& Export = ExportTable[FoundLoaderIndex];

        const int64 DataPos = Export.Offset;
        const int64 ExpectedSize = Export.Size;

        if (DataPos < 0 || ExpectedSize <= 0)
        {
            LOG_ERROR("Invalid export data for object {}. Offset: {}, Size: {}", Object->GetName().ToString(), DataPos, ExpectedSize);
            Object->ClearFlags(OF_Loading);
            return;
        }

        // The cached file bytes are dropped once a package is fully resident; re-open them on demand.
        int32 FileVersion = 0;
        TSharedPtr<const FPackageNameTable> Names;
        TSharedPtr<FPackageFileBytes> Bytes = AcquireLoaderBytes(FileVersion, Names);

        if (!Bytes)
        {
            LOG_ERROR("No loader set for package {}", GetName().ToString());
            Object->ClearFlags(OF_Loading);
            return;
        }

        // its own cursor, bytes and table, so neither a concurrent load nor a concurrent save disturbs it
        FPackageLoader Reader(Bytes, this);
        Reader.SetFileVersion(FileVersion);
        Reader.SetNameTable(Move(Names));
        Reader.SetLoadRequest(&Request);
        Reader.Seek(DataPos);

        Object->PreLoad();

        Object->Serialize(Reader);

        const int64 ActualSize = Reader.Tell() - DataPos;

        if (Reader.HasError())
        {
            LOG_ERROR("Corrupt read loading '{}' from package '{}'; the object is left at its defaults.",
                      Object->GetName().ToString(), GetName().ToString());
        }

        if (ActualSize != ExpectedSize)
        {
            LOG_ERROR("Mismatched size when loading object {}: expected {}, got {}", Object->GetName().ToString(), ExpectedSize, ActualSize);
        }

        // This is what lets serialize and PostLoad split into phases.
        Object->ClearFlags(OF_NeedsLoad | OF_Loading);
        Object->SetFlag(OF_WasLoaded | OF_NeedsPostLoad);

        // Reclaim the cached file bytes once the package is fully resident.
        ConditionalDropLoader();
    }

    bool CPackage::ConditionalPostLoad(CObject* Object)
    {
        if (Object == nullptr || !Object->HasAnyFlag(OF_NeedsPostLoad))
        {
            return false;
        }
        if (ClaimPhase(Object, ELoadPhase::PostLoad) != EClaim::Owned)
        {
            return false;
        }

        FPhaseClaim Claim(Object, ELoadPhase::PostLoad, OF_NeedsPostLoad);
        Object->PostLoad();
        return true;
    }

    void CPackage::LoadObject(CObject* Object)
    {
        LoadHardImports();
        FLoadRequest Request;
        LoadObject(Object, Request);
    }

    void CPackage::LoadHardImports()
    {
        // One that exists is loaded or in another load's hands, and waiting on that from inside a PostLoad could deadlock.
        TVector<FGuid> Missing;
        for (const FObjectImport& Import : ImportTable)
        {
            if (LoadsWithReferrer(Import.Type) && FindObjectImpl(Import.ObjectGUID) == nullptr)
            {
                Missing.Add(Import.ObjectGUID);
            }
        }
        if (!Missing.IsEmpty())
        {
            LoadAssetGraph(Missing);
        }
    }

    void CPackage::LoadObject(CObject* Object, FLoadRequest& Request)
    {
        SerializeObject(Object, Request);
        if (!Request.DefersPostLoad(Object))
        {
            ConditionalPostLoad(Object);
        }
    }

    CObject* CPackage::CreateExportShell(int32 ExportIndex)
    {
        // Every reference to a resident export lands here, and the weak pointer answers without the lock or the hash.
        if (CObject* Resident = ExportTable[ExportIndex].Object.Get(); Resident != nullptr && Resident->GetGUID() == ExportTable[ExportIndex].ObjectGUID)
        {
            return Resident;
        }

        TScopeLock<FRecursiveMutex> Lock(ExportShellMutex);
        FObjectExport& Export = ExportTable[ExportIndex];

        CObject* Object = FindObjectImpl(Export.ObjectGUID);

        if (Object == nullptr)
        {
            CClass* ObjectClass = FindObject<CClass>(Export.ClassName);
            if (ObjectClass == nullptr)
            {
                // Editor data in an uncooked asset is expected to stay unloaded where the editor module never registered its types.
                const bool bEditorDataWithoutEditor = IsEditorTypePackage(Export.ClassPackage) && FindObject<CPackage>(Export.ClassPackage) == nullptr;
                if (!bEditorDataWithoutEditor)
                {
                    LOG_ERROR("CreateExportShell: class '{}' for export '{}' in package '{}' could not be resolved", Export.ClassName, Export.ObjectName, GetName());
                }
                return nullptr;
            }

            Object = NewObjectUnowned(ObjectClass, this, Export.ObjectName, Export.ObjectGUID);
            if (Object == nullptr)
            {
                LOG_ERROR("CreateExportShell: class '{}' for export '{}' in package '{}' can no longer be instantiated", Export.ClassName, Export.ObjectName, GetName());
                return nullptr;
            }
            Object->SetFlag(OF_NeedsLoad);

            if (Object->IsAsset())
            {
                Object->SetFlag(OF_Public);
            }
        }

        Object->LoaderIndex = FObjectPackageIndex::FromExport(ExportIndex).GetRaw();
        Export.Object = Object;

        return Object;
    }

    void CPackage::CreateExportShells()
    {
        for (int32 i = 0; i < ExportTable.Num(); ++i)
        {
            CreateExportShell(i);
        }
    }

    void CPackage::SerializeExports(FLoadRequest& Request)
    {
        for (FObjectExport& Export : ExportTable)
        {
            if (CObject* Object = Export.Object.Get())
            {
                SerializeObject(Object, Request);
            }
        }
    }

    void CPackage::PostLoadExports()
    {
        for (FObjectExport& Export : ExportTable)
        {
            if (CObject* Object = Export.Object.Get())
            {
                ConditionalPostLoad(Object);
            }
        }
    }

    CObject* CPackage::LoadObject(const FGuid& GUID)
    {
        LoadHardImports();
        FLoadRequest Request;
        return LoadObject(GUID, Request);
    }

    CObject* CPackage::LoadObject(const FGuid& GUID, FLoadRequest& Request)
    {
        for (int32 i = 0; i < ExportTable.Num(); ++i)
        {
            if (ExportTable[i].ObjectGUID == GUID)
            {
                return LoadExport(i, Request);
            }
        }

        return nullptr;
    }

    CObject* CPackage::LoadExport(int32 ExportIndex, FLoadRequest& Request)
    {
        CObject* Object = CreateExportShell(ExportIndex);
        if (Object != nullptr)
        {
            LoadObject(Object, Request);
        }
        return Object;
    }

    CObject* CPackage::LoadObjectByName(const FName& Name)
    {
        // An object created since the last save has no export yet, and a loaded one needs no second read.
        CObjectBase* Live = FObjectHashTables::Get().FindObject(Name, this);
        if (Live != nullptr && !Live->HasAnyFlag(OF_NeedsLoad))
        {
            return static_cast<CObject*>(Live);
        }

        for (int32 i = 0; i < ExportTable.Num(); ++i)
        {
            FObjectExport& Export = ExportTable[i];

            if (Export.ObjectName == Name)
            {
                CObject* Object = CreateExportShell(static_cast<int32>(i));
                if (Object == nullptr)
                {
                    return nullptr;
                }

                LoadObject(Object);

                return Object;
            }
        }

        return nullptr;
    }

    CObject* CPackage::LoadAssetGraph(const FGuid& RootGUID)
    {
        LoadAssetGraph(TSpan<const FGuid>(&RootGUID, 1));
        return FindObjectImpl(RootGUID);
    }

    void CPackage::LoadAssetGraph(TSpan<const FGuid> Roots)
    {
        LUMINA_PROFILE_SCOPE();
        FLoadDepthScope Depth;

        FAssetRegistry& Registry = FAssetRegistry::Get();

        // Loaded and post-loaded, so its hard closure is resident too and the walk can stop there.
        const auto IsLoaded = [](const FGuid& Guid)
        {
            const CObject* Object = FindObjectImpl(Guid);
            return Object != nullptr && Object->IsFullyLoaded();
        };

        THashMap<FGuid, int32>      GuidToNode;
        TVector<FFixedString>       NodePaths;
        TVector<THashSet<int32>>    NodeDeps;

        auto GetOrAddNode = [&](const FGuid& Guid, const FAssetDataPtr& Data) -> int32
        {
            auto It = GuidToNode.Find(Guid);
            if (It != nullptr)
            {
                return (*It);
            }
            const int32 Index = NodePaths.Num();
            GuidToNode.TryAdd(Guid, Index);
            NodePaths.Add(Data->Path);
            NodeDeps.Emplace();
            return Index;
        };

        THashSet<FGuid> Visited;
        TVector<FGuid>  Queue;
        for (const FGuid& Root : Roots)
        {
            Queue.Add(Root);
        }

        // The registry names the closure before a file is opened, and each opened package then adds what the registry missed.
        TVector<CPackage*> Packages;
        int32 FirstNew = 0;
        while (!Queue.IsEmpty() || FirstNew < NodePaths.Num())
        {
            while (!Queue.IsEmpty())
            {
                const FGuid Guid = Queue.Last();
                Queue.Pop();

                if (!Visited.TryAdd(Guid) || IsLoaded(Guid))
                {
                    continue;
                }

                // Nothing on disk answers to it, so it is found in memory when a reference to it is read or not at all.
                const FAssetDataPtr Data = Registry.GetAssetByGUID(Guid);
                if (Data == nullptr)
                {
                    continue;
                }

                const int32 NodeIdx = GetOrAddNode(Guid, Data);

                for (const FAssetDependency& Dep : Data->Dependencies)
                {
                    // Only what a reference reads back as a live object loads here, and the rest streams when asked for.
                    if (!LoadsWithReferrer(Dep.Type))
                    {
                        continue;
                    }
                    if (IsLoaded(Dep.TargetGUID))
                    {
                        continue;
                    }

                    if (const FAssetDataPtr DepData = Registry.GetAssetByGUID(Dep.TargetGUID))
                    {
                        const int32 DepIdx = GetOrAddNode(Dep.TargetGUID, DepData);
                        if (DepIdx != NodeIdx)
                        {
                            NodeDeps[NodeIdx].Add(DepIdx);
                        }
                    }
                    Queue.Add(Dep.TargetGUID);
                }
            }

            const int32 NumOpened = NodePaths.Num();
            Packages.SetNum(NumOpened, nullptr);
            if (NumOpened > FirstNew)
            {
                Jobs::ParallelFor((uint32)(NumOpened - FirstNew), [&](uint32 i)
                {
                    Packages[FirstNew + i] = LoadPackage(NodePaths[FirstNew + i]);
                }, 1);
            }

            const int32 FirstOpened = FirstNew;
            FirstNew = NumOpened;
            for (int32 NodeIdx = FirstOpened; NodeIdx < NumOpened; ++NodeIdx)
            {
                if (Packages[NodeIdx] == nullptr)
                {
                    continue;
                }
                for (const FObjectImport& Import : Packages[NodeIdx]->ImportTable)
                {
                    if (!LoadsWithReferrer(Import.Type) || IsLoaded(Import.ObjectGUID))
                    {
                        continue;
                    }
                    if (const int32* DepIdx = GuidToNode.Find(Import.ObjectGUID))
                    {
                        if (*DepIdx != NodeIdx)
                        {
                            NodeDeps[NodeIdx].Add(*DepIdx);
                        }
                    }
                    else if (const FAssetDataPtr DepData = Registry.GetAssetByGUID(Import.ObjectGUID))
                    {
                        // Taken first, since adding the node can move the list this one's edges live in.
                        const int32 AddedIdx = GetOrAddNode(Import.ObjectGUID, DepData);
                        NodeDeps[NodeIdx].Add(AddedIdx);
                        Queue.Add(Import.ObjectGUID);
                    }
                }
            }
        }

        const int32 NumNodes = NodePaths.Num();
        if (NumNodes == 0)
        {
            return;
        }

        // Need to create the shells to assets actually have a live pointer reference.
        Jobs::ParallelFor((uint32)NumNodes, [&](uint32 i)
        {
            if (Packages[i])
            {
                Packages[i]->CreateExportShells();
            }
        }, 1);

        THashSet<CPackage*> ClosureSet;
        ClosureSet.Reserve(NumNodes);
        for (CPackage* P : Packages)
        {
            if (P)
            {
                ClosureSet.Add(P);
            }
        }

        Jobs::ParallelFor((uint32)NumNodes, [&](uint32 i)
        {
            if (Packages[i])
            {
                FLoadRequest Request{ &ClosureSet };
                Packages[i]->SerializeExports(Request);
            }
        }, 1);

        // Leaf-first levels in one pass over the edges, where rescanning every node per wave was quadratic in the depth.
        TVector<int32>          Pending(NumNodes, 0);
        TVector<TVector<int32>> Dependents(NumNodes);
        for (int32 i = 0; i < NumNodes; ++i)
        {
            Pending[i] = NodeDeps[i].Num();
            for (int32 Dep : NodeDeps[i])
            {
                Dependents[Dep].Add(i);
            }
        }

        TVector<uint8> Processed(NumNodes, 0);
        TVector<int32> Wave;
        TVector<int32> Next;
        for (int32 i = 0; i < NumNodes; ++i)
        {
            if (Pending[i] == 0)
            {
                Wave.Add(i);
            }
        }

        int32 Remaining = NumNodes;
        while (Remaining > 0)
        {
            if (Wave.IsEmpty())
            {
                // A dependency cycle breaks by taking them all at once, and the per-asset guards order the rest.
                for (int32 i = 0; i < NumNodes; ++i)
                {
                    if (!Processed[i])
                    {
                        Wave.Add(i);
                    }
                }
            }

            Jobs::ParallelFor((uint32)Wave.Num(), [&](uint32 k)
            {
                const int32 Idx = Wave[k];
                if (Packages[Idx])
                {
                    Packages[Idx]->PostLoadExports();
                }
            }, 1);

            Next.Reset();
            for (int32 Idx : Wave)
            {
                Processed[Idx] = 1;
                --Remaining;
                for (int32 Dependent : Dependents[Idx])
                {
                    if (--Pending[Dependent] == 0 && !Processed[Dependent])
                    {
                        Next.Add(Dependent);
                    }
                }
            }
            Wave = Move(Next);
        }
    }

    bool CPackage::IsLoadingOnThisThread()
    {
        return GLoadDepth > 0;
    }

    bool CPackage::FullyLoad()
    {
        LoadHardImports();
        bool bAllOk = true;
        for (int32 i = 0; i < ExportTable.Num(); ++i)
        {
            FLoadRequest Request;
            if (LoadExport(i, Request) == nullptr)
            {
                bAllOk = false;
            }
        }

        return bAllOk;
    }

    CObject* CPackage::FindObjectInPackage(const FName& Name)
    {
        for (const FObjectExport& Export : ExportTable)
        {
            if (Export.ObjectName == Name)
            {
                return Export.Object.Get();
            }
        }

        return nullptr;
    }

    CObject* CPackage::IndexToObject(const FObjectPackageIndex& Index)
    {
        FLoadRequest Request;
        return IndexToObject(Index, Request);
    }

    CObject* CPackage::IndexToObject(const FObjectPackageIndex& Index, FLoadRequest& Request)
    {
        if (Index.IsNull())
        {
            return nullptr;
        }
        
        if (Index.IsImport())
        {
            int32 ArrayIndex = Index.GetArrayIndex();
            if (ArrayIndex >= ImportTable.Num())
            {
                LOG_WARN("Failed to find an object in the import table {}", ArrayIndex);
                return nullptr;
            }

            FObjectImport& Import = ImportTable[ArrayIndex];

            // A package referenced many times resolves once, and the rest read the pointer instead of the hash.
            if (CObject* Resolved = Import.Object.Get(); Resolved != nullptr && Resolved->GetGUID() == Import.ObjectGUID)
            {
                return Resolved;
            }

            // Reading a reference loads nothing, since whoever started this load brought the hard imports in first.
            CObject* Found = FindObjectImpl(Import.ObjectGUID);
            Import.Object = Found;
            return Found;
        }

        if (Index.IsExport())
        {
            int32 ArrayIndex = Index.GetArrayIndex();
            if (ArrayIndex >= ExportTable.Num())
            {
                LOG_WARN("Failed to find an object in the export table {}", ArrayIndex);
                return nullptr;
            }

            return LoadExport(ArrayIndex, Request);
        }

        return nullptr;
    }

#if USING(WITH_EDITOR)
    FPackageThumbnail* CPackage::GetPackageThumbnail()
    {
        FScopeLock Lock(ThumbnailMutex);

        if (PackageThumbnail == nullptr)
        {
            PackageThumbnail = MakeUnique<FPackageThumbnail>();
        }

        return PackageThumbnail.get();
    }
#endif

    FFixedString CPackage::GetPackagePath() const
    {
        FFixedString Path(*GetName(), GetName().Len());
        AddPackageExt(Path);
        
        return Path;
    }
}
