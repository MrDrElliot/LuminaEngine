#pragma once

#include "Containers/String.h"

namespace Lumina
{
    // The TOC sits last at TocOffset so blobs append without seeking.

    static constexpr uint32 PAK_MAGIC   = 0x4B41504Cu; // 'LPAK'
    static constexpr uint32 PAK_VERSION = 4u;

    // Compression payoff threshold; entries below this are stored raw.
    static constexpr size_t PAK_COMPRESSION_MIN_SIZE = 256;

    // Every entry is cut into blocks of this many bytes, so a ranged read inflates only the blocks it touches.
    static constexpr int64 PAK_BLOCK_SIZE = 128 * 1024;

    // Entries start on a multiple of this, so one mapped in place can be read through the structs it holds.
    static constexpr uint64 PAK_ENTRY_ALIGNMENT = 16;

    struct FPakHeader
    {
        uint32 Magic;
        uint32 Version;
        uint64 TocOffset;
        uint32 EntryCount;
        uint32 BlockCount;
    };
    static_assert(sizeof(FPakHeader) == 24, "FPakHeader on-disk size must be stable");

    // A block is deflated when it takes fewer bytes on disk than it holds, and stored as is otherwise.
    struct FPakBlock
    {
        uint64 Hash = 0;    // xxh64 of the block's bytes on disk
        uint32 End  = 0;    // where its bytes on disk end, counted from the entry's offset
        uint32 _Pad = 0;
    };
    static_assert(sizeof(FPakBlock) == 16, "FPakBlock on-disk size must be stable");

    struct FPakEntry
    {
        int64 Offset     = 0;
        int32 Size       = 0;   // uncompressed
        int32 FirstBlock = 0;
    };

    constexpr int32 PakBlockCount(int64 Size)
    {
        return static_cast<int32>((Size + PAK_BLOCK_SIZE - 1) / PAK_BLOCK_SIZE);
    }
}
