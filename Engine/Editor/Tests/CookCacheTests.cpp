#include <gtest/gtest.h>

#include "Cooker/CookCache.h"

using namespace Lumina;

TEST(CookCache, KeyFollowsTheSourceAndTheEngineVersion)
{
    constexpr uint64 SourceHash = 0x1234567890abcdefull;
    EXPECT_EQ(FCookCache::MakeKey(SourceHash, 100), FCookCache::MakeKey(SourceHash, 100));
    EXPECT_NE(FCookCache::MakeKey(SourceHash, 100), FCookCache::MakeKey(SourceHash, 101));
    EXPECT_NE(FCookCache::MakeKey(SourceHash, 100), FCookCache::MakeKey(SourceHash + 1, 100));
}

TEST(CookCache, AnAssetSavedWithoutAHashIsNeverCached)
{
    EXPECT_EQ(FCookCache::MakeKey(0, 176), 0u);
}
