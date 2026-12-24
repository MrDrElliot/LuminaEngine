#include <utility>

#include <gtest/gtest.h>

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Compression/Inflate.h"

using namespace Lumina;

namespace LuminaInflateTests
{
    // Runs that repeat from every short distance back, most of them overlapping what they write.
    TVector<uint8> Overlaps()
    {
        TVector<uint8> Bytes;
        for (int32 Distance = 1; Distance <= 40; ++Distance)
        {
            for (int32 i = 0; i < Distance; ++i)
            {
                Bytes.Add(static_cast<uint8>((Distance * 7 + i * i) % 11));
            }
            for (int32 i = 0; i < Distance * 2 + 3; ++i)
            {
                const uint8 Repeated = Bytes[Bytes.Num() - Distance];
                Bytes.Add(Repeated);
            }
        }
        return Bytes;
    }

    // Each symbol is about as common as the two before it together, which gives the rarest the longest codes.
    TVector<uint8> Skewed()
    {
        TVector<uint8> Bytes;
        int32 Count = 1;
        int32 Next  = 1;
        for (int32 Symbol = 0; Symbol < 14; ++Symbol)
        {
            for (int32 i = 0; i < Count; ++i)
            {
                Bytes.Add(static_cast<uint8>(Symbol * 17));
            }
            Next += std::exchange(Count, Next);
        }
        uint32 State = 1;
        for (int32 i = Bytes.Num() - 1; i > 0; --i)
        {
            State = State * 1664525u + 1013904223u;
            std::swap(Bytes[i], Bytes[static_cast<int32>((State >> 8) % static_cast<uint32>(i + 1))]);
        }
        return Bytes;
    }

    struct FStream
    {
        TVector<uint8> Zlib;
        TVector<uint8> Content;
    };

    TVector<uint8> FromHex(FStringView Hex)
    {
        const auto Digit = [&](int32 i) { return Hex[i] <= '9' ? Hex[i] - '0' : Hex[i] - 'a' + 10; };
        TVector<uint8> Bytes;
        for (int32 i = 0; i < Hex.Len(); i += 2)
        {
            Bytes.Add(static_cast<uint8>(Digit(i) * 16 + Digit(i + 1)));
        }
        return Bytes;
    }

    // Written by zlib with codes of its own, with the fixed ones, with codes of up to 13 bits, and uncompressed.
    TVector<FStream> Streams()
    {
        TVector<uint8> Start = Skewed();
        Start.SetNum(40);
        return
        {
            { FromHex(
                "78daad545996c42008046511ee7fe099de269d44117d934581e2aba842f5f1547abf0ec727eaf4f5972aa0a7c3bc68c5cbc962d55bbb5d58d885483a"
                "7733940250a41b10b762aa56da200224e35ad90887a13660744786a6415c49b18934d4271d41f2cb4fa352a85578b115650f06c10cc8f54368983e09"
                "6656907a101ee72ffeb16af1ef814c0aeff17835390f6c56f94ccfb95c073a2dfd0d17ed3ef079ed983df70491286604b3a4a881a052e593b04682cb"
                "d5cfba1b0a32095c6439166c16b9aa3610741aba893a127c1ebb6b3e34c402d8b1446c9815b4e79889a196e0aea166865bc3ffc59bbbe69d1b76b563"
                "e4d684a1975b8666ce187ebd67ecf5d442d8680a56416e61ec74459b22b950b6dac245925d387b7d3f441732fd"), Overlaps() },
            { FromHex(
                "780163670701661628e462402036762e1624ccc4ccc6c08e42707231b13333a291ac6c9ccc5c1c1c181423132b171b0b0b1b169a8393918d89818189"
                "0d2b8385958389939d9d938903078b819185939599999593851127939d838195918b8b919581831d0f9b99859d91838d8d83911d1c1c7838c0f0e160"
                "616262e160668084163e1e28041938391958b8d861018a970b0e605656760636664480e3e743c29f91999d890b3942080840a3878b99930d35c20889"
                "c0628f8b95093d42090ac12397911333c2098b21e29e155b82204290980443528ac291a08812464958b8121c71e2a8e90e67822452022d59e24eb0c4"
                "caa0a75a3c099a68298c448d2fc1132f8799e6f166081224b16409fc198614596c3986408622491a6b862294e14893a74ade2437f312ceb0a4aac095"
                "5b89c8d0242bc1999989c9f0a4abc19dd7892a10c85084a72820aec0204715be9282c802852c65780b12620b1cf2d40100441732fd"), Overlaps() },
            { FromHex(
                "780105c1818004411004c15738855338855558855118855668855228855448978fd81bc76a011af343ad6a51c9606fa38c1b5abb7524150d74116ab5"
                "e55eb56c1d7d6b10641643d12ab602fe164b0aca52605e51d3a6d2e0566bdbc59687b002695f590bc5e16aabb5e3ba2a5ebb67f38e5605475777955c"
                "64152b05b529c4897fbc4d96b1786cb92a3aaa1ed383d55547ac447ab1324da96668a382c414c1ad2276ed815b557cd9d6454c810a78a55a850b2ca8"
                "55c3ab56e74a54a366c84af9246280a02bcaa222e8001a4e0dd3550a6b510ad6486da256cd1c7f2ada19d66a14a298553b157a350a9516d5488d6800"
                "b1315752557454b27a414b554dab70fc82ae8b560789428208352b4bbb0567d451f101d8e8815b4529a5aacd1eb68d5e439bba75b15fac2128ba166d"
                "24b2648bbea23c86c4e0725519459bba688e31203c9a561b625d2245bd61c63e5bb1155715a31e4b55ad9655069a55238262bd9e54042affb2b5ea54"), Skewed() },
            { FromHex(
                "7801012800d7ff9977aadd88ddbbddddbbccccccccbbaaddaa33ccddddddbbddddddddbbccddddddccaa88ccddbb77606c1e05"), Start },
        };
    }

    bool Decompress(const TVector<uint8>& Zlib, TVector<uint8>& Out)
    {
        return Compression::InflateZlib(TSpan64<const uint8>(Zlib.GetData(), Zlib.Num()), TSpan64<uint8>(Out.GetData(), Out.Num()));
    }

    TEST(Inflate, ReadsEveryKindOfBlock)
    {
        for (const FStream& Stream : Streams())
        {
            TVector<uint8> Out(Stream.Content.Num(), 0xCD);
            ASSERT_TRUE(Decompress(Stream.Zlib, Out));
            EXPECT_EQ(Out, Stream.Content);
        }
    }

    TEST(Inflate, OnlyFillsTheExactSize)
    {
        for (const FStream& Stream : Streams())
        {
            for (const int32 Difference : { -1, 1 })
            {
                TVector<uint8> Out(Stream.Content.Num() + Difference);
                EXPECT_FALSE(Decompress(Stream.Zlib, Out));
            }
        }
    }

    TEST(Inflate, NoticesDamage)
    {
        for (const FStream& Stream : Streams())
        {
            TVector<uint8> Out(Stream.Content.Num());
            for (int32 Length = 0; Length < Stream.Zlib.Num(); ++Length)
            {
                TVector<uint8> Cut = Stream.Zlib;
                Cut.SetNum(Length);
                EXPECT_FALSE(Decompress(Cut, Out)) << Length;
            }
            for (int32 Bit = 0; Bit < Stream.Zlib.Num() * 8; ++Bit)
            {
                TVector<uint8> Flipped = Stream.Zlib;
                Flipped[Bit / 8] ^= static_cast<uint8>(1 << Bit % 8);
                // The bits that only fill up the last byte of the blocks change nothing.
                EXPECT_TRUE(!Decompress(Flipped, Out) || Out == Stream.Content) << Bit;
            }
        }
    }
}
