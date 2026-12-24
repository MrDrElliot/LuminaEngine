#include "RuntimePCH.h"
#include "BlockCompression.h"

#include "Core/Math/SIMD/VFloat4.h"
#include "Core/Math/SIMD/VInt8.h"
#include "TaskSystem/TaskSystem.h"
#include <cfloat>

namespace Lumina::BlockCompression
{
    using namespace SIMD;

    namespace
    {
        // The format's fixed partition shapes, one bit per texel that belongs to the named subset.
        constexpr uint16 kTwoSubsetSecond[64] =
        {
            0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80,
            0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
            0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE,
            0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
            0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A,
            0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
            0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C,
            0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22
        };

        constexpr uint16 kThreeSubsetSecond[64] =
        {
            0x08CC, 0x8CC8, 0xCC80, 0xEC00, 0x3300, 0x00CC, 0xFF00, 0xCCCC,
            0x0F00, 0x0FF0, 0x00F0, 0x4444, 0x6666, 0x2222, 0x136C, 0x008C,
            0x36C8, 0x08CE, 0x3330, 0xF000, 0x00EE, 0x8888, 0x22C0, 0x4430,
            0x0C22, 0x0344, 0x6996, 0x9960, 0x0330, 0x0066, 0xC22C, 0x8C00,
            0x1300, 0xC400, 0x004C, 0x2222, 0x00F0, 0x2492, 0x2942, 0xC30C,
            0xC03C, 0x00AA, 0xAA00, 0x3030, 0xC0C0, 0x9090, 0xA00A, 0xAAA0,
            0x0AAA, 0xE0E0, 0x7070, 0x6660, 0x0EE0, 0x0770, 0x0666, 0x6600,
            0x0066, 0x0CC0, 0x0330, 0x6000, 0x8080, 0x1010, 0x000A, 0x08CE
        };

        constexpr uint16 kThreeSubsetThird[64] =
        {
            0xF600, 0x7300, 0x3310, 0x00CE, 0xCC00, 0xCC00, 0x00CC, 0x3300,
            0xF000, 0xF000, 0xFF00, 0x8888, 0x8888, 0xCCCC, 0xEC80, 0x7310,
            0xC800, 0x3100, 0xCCC0, 0x0CCC, 0xEE00, 0x7700, 0xCC00, 0x3300,
            0x00CC, 0xFC88, 0x0660, 0x6600, 0xC88C, 0xF900, 0x0CC0, 0x7310,
            0xEC80, 0x08CE, 0xEC80, 0x4444, 0x0F00, 0x4924, 0x4294, 0x0C30,
            0x03C0, 0xFF00, 0x5500, 0xCCCC, 0x0C0C, 0x6666, 0x0FF0, 0x5550,
            0xF000, 0x0E0E, 0x8888, 0x9990, 0xE00E, 0x8888, 0xF000, 0x9900,
            0xFF00, 0xC00C, 0xCCCC, 0x9000, 0x0808, 0xEEEE, 0xFFF0, 0x7310
        };

        // The texel in each later subset whose index drops its top bit, which for the first subset is always texel 0.
        constexpr uint8 kTwoSubsetAnchor[64] =
        {
            15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
            15,  2,  8,  2,  2,  8,  8, 15,  2,  8,  2,  2,  8,  8,  2,  2,
            15, 15,  6,  8,  2,  8, 15, 15,  2,  8,  2,  2,  2, 15, 15,  6,
             6,  2,  6,  8, 15, 15,  2,  2, 15, 15, 15, 15, 15,  2,  2, 15
        };

        constexpr uint8 kThreeSubsetSecondAnchor[64] =
        {
             3,  3, 15, 15,  8,  3, 15, 15,  8,  8,  6,  6,  6,  5,  3,  3,
             3,  3,  8, 15,  3,  3,  6, 10,  5,  8,  8,  6,  8,  5, 15, 15,
             8, 15,  3,  5,  6, 10,  8, 15, 15,  3, 15,  5, 15, 15, 15, 15,
             3, 15,  5,  5,  5,  8,  5, 10,  5, 10,  8, 13, 15, 12,  3,  3
        };

        constexpr uint8 kThreeSubsetThirdAnchor[64] =
        {
            15,  8,  8,  3, 15, 15,  3,  8, 15, 15, 15, 15, 15, 15, 15,  8,
            15,  8, 15,  3, 15,  8, 15,  8,  3, 15,  6, 10, 15, 15, 10,  8,
            15,  3, 15, 10, 10,  8,  9, 10,  6, 15,  8, 15,  3,  6,  6,  8,
            15,  3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,  3, 15, 15,  8
        };

        struct FMode
        {
            int32 Subsets;
            int32 PartitionBits;
            int32 RotationBits;
            int32 SelectorBits;
            int32 ColorBits;
            int32 AlphaBits;
            int32 PBitsPerSubset;
            int32 IndexBits;
            int32 SecondIndexBits;
        };

        constexpr FMode kModes[8] =
        {
            { 3, 4, 0, 0, 4, 0, 2, 3, 0 },
            { 2, 6, 0, 0, 6, 0, 1, 3, 0 },
            { 3, 6, 0, 0, 5, 0, 0, 2, 0 },
            { 2, 6, 0, 0, 7, 0, 2, 2, 0 },
            { 1, 0, 2, 1, 5, 6, 0, 2, 3 },
            { 1, 0, 2, 0, 7, 8, 0, 2, 2 },
            { 1, 0, 0, 0, 7, 7, 2, 4, 0 },
            { 2, 6, 0, 0, 5, 5, 2, 2, 0 },
        };

        constexpr int32 kMaxSubsets = 3;

        int32 SubsetOf(int32 Subsets, int32 Partition, int32 Texel)
        {
            switch (Subsets)
            {
            case 2:  return (kTwoSubsetSecond[Partition] >> Texel) & 1;
            case 3:  return ((kThreeSubsetSecond[Partition] >> Texel) & 1) + ((kThreeSubsetThird[Partition] >> Texel) & 1) * 2;
            default: return 0;
            }
        }

        uint32 SubsetTexels(int32 Subsets, int32 Partition, int32 Subset)
        {
            const uint32 Second = Subsets == 2 ? kTwoSubsetSecond[Partition] : Subsets == 3 ? kThreeSubsetSecond[Partition] : 0u;
            const uint32 Third  = Subsets == 3 ? kThreeSubsetThird[Partition] : 0u;
            return Subset == 0 ? 0xFFFFu & ~(Second | Third) : Subset == 1 ? Second : Third;
        }

        int32 AnchorOf(int32 Subsets, int32 Partition, int32 Subset)
        {
            if (Subset == 0)
            {
                return 0;
            }
            return Subsets == 2 ? kTwoSubsetAnchor[Partition] : Subset == 1 ? kThreeSubsetSecondAnchor[Partition] : kThreeSubsetThirdAnchor[Partition];
        }

        // Repeats the top bits below the value, which is how both formats widen an endpoint to eight bits.
        constexpr int32 Widen(int32 Value, int32 Bits)
        {
            return (Value << (8 - Bits)) | (Value >> (2 * Bits - 8));
        }

        constexpr int32 WidenEndpoint(int32 Stored, int32 Bits, int32 PBit)
        {
            return PBit < 0 ? Widen(Stored, Bits) : Widen((Stored << 1) | PBit, Bits + 1);
        }

        // The nearest storable endpoint to each eight bit value, and what it widens back to.
        struct FQuantizer
        {
            uint8 Stored[256] = {};
            uint8 Value[256] = {};

            constexpr FQuantizer() = default;

            constexpr FQuantizer(int32 Bits, int32 PBit)
            {
                const int32 Top = (1 << Bits) - 1;
                for (int32 Wanted = 0; Wanted < 256; ++Wanted)
                {
                    const int32 Guess = (Wanted * Top + 127) / 255;
                    int32 BestError = 256;
                    for (int32 Trial = Guess - 1; Trial <= Guess + 1; ++Trial)
                    {
                        if (Trial < 0 || Trial > Top)
                        {
                            continue;
                        }
                        const int32 Widened = WidenEndpoint(Trial, Bits, PBit);
                        const int32 Error = Widened > Wanted ? Widened - Wanted : Wanted - Widened;
                        if (Error < BestError)
                        {
                            BestError = Error;
                            Stored[Wanted] = (uint8)Trial;
                            Value[Wanted] = (uint8)Widened;
                        }
                    }
                }
            }
        };

        constexpr int32 kMinEndpointBits = 4;

        struct FQuantizers
        {
            FQuantizer Table[5][3];

            constexpr FQuantizers()
            {
                for (int32 Bits = kMinEndpointBits; Bits <= 8; ++Bits)
                {
                    for (int32 PBit = -1; PBit <= (Bits < 8 ? 1 : -1); ++PBit)
                    {
                        Table[Bits - kMinEndpointBits][PBit + 1] = FQuantizer(Bits, PBit);
                    }
                }
            }
        };

        constexpr FQuantizers kQuantizers;

        const FQuantizer& QuantizerFor(int32 Bits, int32 PBit)
        {
            return kQuantizers.Table[Bits - kMinEndpointBits][PBit + 1];
        }

        // How each format blends its endpoints. BC7 rounds weights to 64ths and values to integers, and BC1 does neither.
        struct FBC7Blend
        {
            static constexpr float kBias = 0.5f;
            static FORCEINLINE VFloat8 Weight(VFloat8 Index, float Last) { return Round(Index * VFloat8(64.0f / Last)) * VFloat8(1.0f / 64.0f); }
            static FORCEINLINE VFloat8 Finish(VFloat8 Value)             { return Floor(Value); }
        };

        struct FBC1Blend
        {
            static constexpr float kBias = 0.0f;
            static FORCEINLINE VFloat8 Weight(VFloat8 Index, float Last) { return Index * VFloat8(1.0f / Last); }
            static FORCEINLINE VFloat8 Finish(VFloat8 Value)             { return Value; }
        };

        // Channels first, then texels 0 to 7 and 8 to 15.
        template<int32 N>
        struct TTexels
        {
            VFloat8 C[N][2];
        };

        struct FTexelMask
        {
            VFloat8 M[2];
            float   Count;

            explicit FTexelMask(uint32 Texels)
                : Count((float)std::popcount(Texels))
            {
                const VInt8 Bits[2] = { VInt8(1, 2, 4, 8, 16, 32, 64, 128), VInt8(256, 512, 1024, 2048, 4096, 8192, 16384, 32768) };
                for (int32 Half = 0; Half < 2; ++Half)
                {
                    M[Half] = AsFloat(CmpEq(And(VInt8((int32)Texels), Bits[Half]), Bits[Half]));
                }
            }
        };

        // Four wide whatever the format uses, so both ends load and store as one register each.
        struct LUMINA_SIMD_ALIGN16 FEndpoints
        {
            float V[2][4] = {};
        };

        // The sum of each register's lanes.
        FORCEINLINE VFloat4 HorizontalSums(VFloat8 A, VFloat8 B, VFloat8 C, VFloat8 D)
        {
            const __m256 Pairs = _mm256_hadd_ps(_mm256_hadd_ps(A, B), _mm256_hadd_ps(C, D));
            return _mm_add_ps(_mm256_castps256_ps128(Pairs), _mm256_extractf128_ps(Pairs, 1));
        }

        FORCEINLINE void StoreClamped(VFloat4 Value, float* Out)
        {
            Min(Max(Value, VFloat4::Zero()), VFloat4(255.0f)).StoreAligned(Out);
        }

        // The line through the texels along their direction of greatest spread, cut off where they end.
        template<int32 N>
        FEndpoints FindLine(const TTexels<N>& Texels, const FTexelMask& Mask)
        {
            FEndpoints Out;
            if constexpr (N == 1)
            {
                Out.V[0][0] = Math::Min(HorizontalMin(Select(Mask.M[0], Texels.C[0][0], VFloat8(255.0f))), HorizontalMin(Select(Mask.M[1], Texels.C[0][1], VFloat8(255.0f))));
                Out.V[1][0] = Math::Max(HorizontalMax(And(Mask.M[0], Texels.C[0][0])), HorizontalMax(And(Mask.M[1], Texels.C[0][1])));
                return Out;
            }
            else
            {
                VFloat8 Sums[4] = {};
                for (int32 c = 0; c < N; ++c)
                {
                    Sums[c] = And(Mask.M[0], Texels.C[c][0]) + And(Mask.M[1], Texels.C[c][1]);
                }
                const VFloat4 Mean = HorizontalSums(Sums[0], Sums[1], Sums[2], Sums[3]) * VFloat4(1.0f / Mask.Count);
                LUMINA_SIMD_ALIGN16 float Middle[4];
                Mean.StoreAligned(Middle);

                TTexels<N> Centered;
                for (int32 c = 0; c < N; ++c)
                {
                    for (int32 Half = 0; Half < 2; ++Half)
                    {
                        Centered.C[c][Half] = And(Mask.M[Half], Texels.C[c][Half] - VFloat8(Middle[c]));
                    }
                }

                VFloat8 Products[4][4] = {};
                for (int32 i = 0; i < N; ++i)
                {
                    for (int32 j = i; j < N; ++j)
                    {
                        Products[i][j] = Products[j][i] = MulAdd(Centered.C[i][0], Centered.C[j][0], Centered.C[i][1] * Centered.C[j][1]);
                    }
                }

                VFloat4 Columns[4];
                LUMINA_SIMD_ALIGN16 float Covariance[4][4];
                for (int32 i = 0; i < 4; ++i)
                {
                    Columns[i] = i < N ? HorizontalSums(Products[i][0], Products[i][1], Products[i][2], Products[i][3]) : VFloat4::Zero();
                    Columns[i].StoreAligned(Covariance[i]);
                }

                // Starts from the widest channel, and scaling by the trace keeps every step near one.
                const VFloat4 Variances(Covariance[0][0], Covariance[1][1], Covariance[2][2], Covariance[3][3]);
                const int32 Widest = std::countr_zero((uint32)MoveMask(CmpEq(Variances, VFloat4(HorizontalMax(Variances)))) | 8u);
                const VFloat4 Scale = Reciprocal(Max(VFloat4(HorizontalSum(Variances)), VFloat4(1e-6f)));
                for (VFloat4& Column : Columns)
                {
                    Column = Column * Scale;
                }
                constexpr int32 kPowerIterations = 4;
                VFloat4 Axis = Columns[Widest];
                for (int32 Iteration = 0; Iteration < kPowerIterations; ++Iteration)
                {
                    Axis = MulAdd(Columns[0], SplatX(Axis), Columns[1] * SplatY(Axis)) + MulAdd(Columns[2], SplatZ(Axis), Columns[3] * SplatW(Axis));
                }

                LUMINA_SIMD_ALIGN16 float Direction[4];
                Axis.StoreAligned(Direction);
                VFloat8 Along[2] = { Centered.C[0][0] * VFloat8(Direction[0]), Centered.C[0][1] * VFloat8(Direction[0]) };
                for (int32 c = 1; c < N; ++c)
                {
                    Along[0] = MulAdd(Centered.C[c][0], VFloat8(Direction[c]), Along[0]);
                    Along[1] = MulAdd(Centered.C[c][1], VFloat8(Direction[c]), Along[1]);
                }
                const float InvLengthSquared = 1.0f / Math::Max(Dot(Axis, Axis), 1e-20f);
                const VFloat4 Low(HorizontalMin(Min(Along[0], Along[1])) * InvLengthSquared);
                const VFloat4 High(HorizontalMax(Max(Along[0], Along[1])) * InvLengthSquared);
                StoreClamped(MulAdd(Axis, Low, Mean), Out.V[0]);
                StoreClamped(MulAdd(Axis, High, Mean), Out.V[1]);
                return Out;
            }
        }

        // Gives every texel its closest step between the endpoints and returns the squared error over the masked ones.
        template<typename TBlend, int32 N>
        FORCEINLINE float FitIndices(const TTexels<N>& Texels, const FTexelMask& Mask, const FEndpoints& Ends, float Last, VFloat8 (&OutIndex)[2])
        {
            VFloat8 Start[N];
            VFloat8 Delta[N];
            float LengthSquared = 0.0f;
            float StartAlong = 0.0f;
            for (int32 c = 0; c < N; ++c)
            {
                const float D = Ends.V[1][c] - Ends.V[0][c];
                LengthSquared += D * D;
                StartAlong += D * Ends.V[0][c];
                Start[c] = VFloat8(Ends.V[0][c] + TBlend::kBias);
                Delta[c] = VFloat8(D);
            }
            const VFloat8 ToSteps(LengthSquared > 0.0f ? Last / LengthSquared : 0.0f);
            const VFloat8 Origin(StartAlong);

            VFloat8 Total = VFloat8::Zero();
            for (int32 Half = 0; Half < 2; ++Half)
            {
                VFloat8 Along = Texels.C[0][Half] * Delta[0];
                for (int32 c = 1; c < N; ++c)
                {
                    Along = MulAdd(Texels.C[c][Half], Delta[c], Along);
                }

                const VFloat8 Below = Min(Max(Floor((Along - Origin) * ToSteps), VFloat8::Zero()), VFloat8(Last - 1.0f));
                const VFloat8 Above = Below + VFloat8(1.0f);
                const VFloat8 BelowWeight = TBlend::Weight(Below, Last);
                const VFloat8 AboveWeight = TBlend::Weight(Above, Last);
                VFloat8 BelowError = VFloat8::Zero();
                VFloat8 AboveError = VFloat8::Zero();
                for (int32 c = 0; c < N; ++c)
                {
                    const VFloat8 BelowOff = TBlend::Finish(MulAdd(BelowWeight, Delta[c], Start[c])) - Texels.C[c][Half];
                    const VFloat8 AboveOff = TBlend::Finish(MulAdd(AboveWeight, Delta[c], Start[c])) - Texels.C[c][Half];
                    BelowError = MulAdd(BelowOff, BelowOff, BelowError);
                    AboveError = MulAdd(AboveOff, AboveOff, AboveError);
                }
                OutIndex[Half] = Select(CmpLt(AboveError, BelowError), Above, Below);
                Total += And(Mask.M[Half], Min(AboveError, BelowError));
            }
            return HorizontalSum(Total);
        }

        // The endpoints that minimize the squared error if every texel keeps its index, or false when all of them share one.
        template<typename TBlend, int32 N>
        bool SolveEndpoints(const TTexels<N>& Texels, const FTexelMask& Mask, const VFloat8 (&Index)[2], float Last, FEndpoints& Out)
        {
            VFloat8 ToEnd[2];
            VFloat8 ToStart[2];
            for (int32 Half = 0; Half < 2; ++Half)
            {
                const VFloat8 Weight = TBlend::Weight(Index[Half], Last);
                ToEnd[Half]   = And(Mask.M[Half], Weight);
                ToStart[Half] = And(Mask.M[Half], VFloat8(1.0f) - Weight);
            }
            LUMINA_SIMD_ALIGN16 float Overlap[4];
            HorizontalSums(MulAdd(ToStart[0], ToStart[0], ToStart[1] * ToStart[1]), MulAdd(ToEnd[0], ToEnd[0], ToEnd[1] * ToEnd[1]),
                           MulAdd(ToStart[0], ToEnd[0], ToStart[1] * ToEnd[1]), VFloat8::Zero()).StoreAligned(Overlap);
            const float Determinant = Overlap[0] * Overlap[1] - Overlap[2] * Overlap[2];
            if (Determinant < 1e-3f)
            {
                return false;
            }

            VFloat8 Starts[4] = {};
            VFloat8 Ends[4] = {};
            for (int32 c = 0; c < N; ++c)
            {
                Starts[c] = MulAdd(ToStart[0], Texels.C[c][0], ToStart[1] * Texels.C[c][1]);
                Ends[c]   = MulAdd(ToEnd[0], Texels.C[c][0], ToEnd[1] * Texels.C[c][1]);
            }
            const VFloat4 Start = HorizontalSums(Starts[0], Starts[1], Starts[2], Starts[3]);
            const VFloat4 End   = HorizontalSums(Ends[0], Ends[1], Ends[2], Ends[3]);
            const VFloat4 InvDeterminant(1.0f / Determinant);
            StoreClamped((Start * VFloat4(Overlap[1]) - End * VFloat4(Overlap[2])) * InvDeterminant, Out.V[0]);
            StoreClamped((End * VFloat4(Overlap[0]) - Start * VFloat4(Overlap[2])) * InvDeterminant, Out.V[1]);
            return true;
        }

        enum class EPBits : uint8
        {
            None,
            Shared,
            Unique,
            // Mode 6 only reaches an alpha of 255 with both set, so an opaque block gives up the choice.
            BothSet,
        };

        struct FLineFormat
        {
            int32  Bits;
            EPBits PBits;
            float  Last;
        };

        constexpr uint32 ModeBits(std::initializer_list<int32> Modes)
        {
            uint32 Bits = 0;
            for (int32 Mode : Modes)
            {
                Bits |= 1u << Mode;
            }
            return Bits;
        }

        struct FEffortSettings
        {
            uint32 OpaqueModes;
            uint32 AlphaModes;
            int32  Refinements;
            int32  NudgeRounds;
            // Nudges only the winner, which gets most of the gain for a fraction of the time.
            int32  PolishRounds;
            int32  TwoSubsetPartitions;
            int32  ThreeSubsetPartitions;
            int32  BC4SearchRadius;
            bool   bEveryPBit;
            // Squared error over the block that is already too small to see, so the remaining modes are skipped.
            float  GoodEnough;
        };

        constexpr uint32 kEveryOpaqueMode = ModeBits({ 0, 1, 2, 3, 4, 5, 6 });
        constexpr uint32 kEveryAlphaMode  = ModeBits({ 4, 5, 6, 7 });

        constexpr FEffortSettings kEffort[] =
        {
            { ModeBits({ 1, 6 }),          kEveryAlphaMode, 1, 0, 0,  1,  0, 0, false, 48.0f },
            { ModeBits({ 0, 1, 2, 3, 6 }), kEveryAlphaMode, 1, 0, 1,  1,  1, 0, false, 12.0f },
            { kEveryOpaqueMode,            kEveryAlphaMode, 2, 0, 2,  8,  8, 1, true,  2.0f },
            { kEveryOpaqueMode,            kEveryAlphaMode, 4, 4, 0, 16, 16, 2, true,  0.0f },
        };

        const FEffortSettings& SettingsFor(EEffort Effort)
        {
            return kEffort[(int32)Effort];
        }

        template<int32 N>
        struct TLine
        {
            float      Error = FLT_MAX;
            FEndpoints Ends;
            VFloat8    Index[2];
            uint8      Stored[2][N];
            int8       PBit[2];
        };

        template<int32 N>
        TLine<N> FitQuantized(const TTexels<N>& Texels, const FTexelMask& Mask, const FLineFormat& Format, const FEndpoints& Ideal, bool bEveryPBit)
        {
            struct FEnd
            {
                float Value[N];
                uint8 Stored[N];
                float Error;
            };
            FEnd Options[2][2] = {};
            const int32 FirstPBit = Format.PBits == EPBits::BothSet ? 1 : 0;
            const int32 LastPBit  = Format.PBits == EPBits::None ? 0 : 1;
            for (int32 End = 0; End < 2; ++End)
            {
                for (int32 PBit = FirstPBit; PBit <= LastPBit; ++PBit)
                {
                    const FQuantizer& Quantizer = QuantizerFor(Format.Bits, Format.PBits == EPBits::None ? -1 : PBit);
                    FEnd& Option = Options[End][PBit];
                    Option.Error = 0.0f;
                    for (int32 c = 0; c < N; ++c)
                    {
                        const int32 Wanted = (int32)(Ideal.V[End][c] + 0.5f);
                        Option.Stored[c] = Quantizer.Stored[Wanted];
                        Option.Value[c]  = (float)Quantizer.Value[Wanted];
                        const float Off  = Option.Value[c] - Ideal.V[End][c];
                        Option.Error += Off * Off;
                    }
                }
            }

            TLine<N> Trials[4];
            int32 Count = 0;
            int32 Best = 0;
            const int32 Preferred[2] = { Options[0][1].Error < Options[0][0].Error ? 1 : 0, Options[1][1].Error < Options[1][0].Error ? 1 : 0 };
            for (int32 First = FirstPBit; First <= LastPBit; ++First)
            {
                for (int32 Second = FirstPBit; Second <= LastPBit; ++Second)
                {
                    if ((Format.PBits == EPBits::Shared && First != Second)
                        || (Format.PBits == EPBits::Unique && !bEveryPBit && (First != Preferred[0] || Second != Preferred[1])))
                    {
                        continue;
                    }

                    TLine<N>& Trial = Trials[Count];
                    const FEnd* const Ends[2] = { &Options[0][First], &Options[1][Second] };
                    for (int32 End = 0; End < 2; ++End)
                    {
                        for (int32 c = 0; c < N; ++c)
                        {
                            Trial.Ends.V[End][c] = Ends[End]->Value[c];
                            Trial.Stored[End][c] = Ends[End]->Stored[c];
                        }
                    }
                    Trial.PBit[0] = (int8)(Format.PBits == EPBits::None ? -1 : First);
                    Trial.PBit[1] = (int8)(Format.PBits == EPBits::None ? -1 : Second);
                    Trial.Error = FitIndices<FBC7Blend>(Texels, Mask, Trial.Ends, Format.Last, Trial.Index);
                    Best = Trial.Error < Trials[Best].Error ? Count : Best;
                    ++Count;
                }
            }
            return Trials[Best];
        }

        // Moves one stored endpoint channel at a time by one step, for the gains rounding each channel alone cannot reach.
        template<typename TBlend, int32 N, typename TWiden>
        void NudgeEndpoints(const TTexels<N>& Texels, const FTexelMask& Mask, const int32 (&Top)[N], float Last, int32 Rounds, TWiden&& WidenAt, TLine<N>& Best)
        {
            for (int32 Round = 0; Round < Rounds; ++Round)
            {
                bool bImproved = false;
                for (int32 End = 0; End < 2; ++End)
                {
                    for (int32 c = 0; c < N; ++c)
                    {
                        for (int32 Step = -1; Step <= 1; Step += 2)
                        {
                            const int32 Moved = Best.Stored[End][c] + Step;
                            if (Moved < 0 || Moved > Top[c])
                            {
                                continue;
                            }
                            TLine<N> Trial = Best;
                            Trial.Stored[End][c] = (uint8)Moved;
                            Trial.Ends.V[End][c] = (float)WidenAt(Moved, c, Best.PBit[End]);
                            Trial.Error = FitIndices<TBlend>(Texels, Mask, Trial.Ends, Last, Trial.Index);
                            if (Trial.Error < Best.Error)
                            {
                                Best = Trial;
                                bImproved = true;
                            }
                        }
                    }
                }
                if (!bImproved)
                {
                    return;
                }
            }
        }

        template<int32 N>
        TLine<N> EncodeLine(const TTexels<N>& Texels, const FTexelMask& Mask, const FLineFormat& Format, const FEffortSettings& Settings)
        {
            FEndpoints Ideal = FindLine(Texels, Mask);
            TLine<N> Best;
            for (int32 Pass = 0; Pass <= Settings.Refinements; ++Pass)
            {
                const TLine<N> Trial = FitQuantized(Texels, Mask, Format, Ideal, Settings.bEveryPBit);
                if (Trial.Error >= Best.Error)
                {
                    break;
                }
                Best = Trial;
                if (Best.Error == 0.0f || !SolveEndpoints<FBC7Blend>(Texels, Mask, Best.Index, Format.Last, Ideal))
                {
                    break;
                }
            }

            if (Settings.NudgeRounds > 0 && Best.Error > 0.0f)
            {
                int32 Top[N];
                for (int32& Value : Top)
                {
                    Value = (1 << Format.Bits) - 1;
                }
                NudgeEndpoints<FBC7Blend>(Texels, Mask, Top, Format.Last, Settings.NudgeRounds,
                    [&Format](int32 Stored, int32, int32 PBit) { return WidenEndpoint(Stored, Format.Bits, PBit); }, Best);
            }
            return Best;
        }

        struct FBC7Encoding
        {
            float Error = FLT_MAX;
            int32 Mode = 0;
            int32 Partition = 0;
            int32 Rotation = 0;
            int32 Selector = 0;
            uint8 Stored[kMaxSubsets][2][4] = {};
            int8  PBit[kMaxSubsets][2] = {};
            // Color, then alpha for the two modes that index it separately.
            uint8 Index[2][kTexelsPerBlock] = {};
        };

        struct FBitWriter
        {
            uint64 Words[2] = {};
            int32  Position = 0;

            void Put(uint64 Value, int32 Bits)
            {
                const int32 Shift = Position & 63;
                Words[Position >> 6] |= Value << Shift;
                if (Shift + Bits > 64)
                {
                    Words[1] |= Value >> (64 - Shift);
                }
                Position += Bits;
            }
        };

        struct FBitReader
        {
            uint64 Words[2];
            int32  Position = 0;

            uint32 Take(int32 Bits)
            {
                const int32 Shift = Position & 63;
                uint64 Value = Bits > 0 ? Words[Position >> 6] >> Shift : 0;
                if (Shift + Bits > 64)
                {
                    Value |= Words[1] << (64 - Shift);
                }
                Position += Bits;
                return (uint32)(Value & ((1ull << Bits) - 1));
            }
        };

        // An anchor's top index bit is not stored, so a subset whose anchor needs it runs its line the other way.
        void ClearAnchorBit(FBC7Encoding& Encoding, int32 Set, int32 Subset, int32 IndexBits, int32 FirstChannel, int32 EndChannel)
        {
            const int32 Subsets = kModes[Encoding.Mode].Subsets;
            const int32 Last = (1 << IndexBits) - 1;
            if (Encoding.Index[Set][AnchorOf(Subsets, Encoding.Partition, Subset)] <= Last / 2)
            {
                return;
            }
            const uint32 Members = SubsetTexels(Subsets, Encoding.Partition, Subset);
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                Encoding.Index[Set][Texel] ^= (uint8)(((Members >> Texel) & 1) * Last);
            }
            for (int32 c = FirstChannel; c < EndChannel; ++c)
            {
                Memory::Swap(Encoding.Stored[Subset][0][c], Encoding.Stored[Subset][1][c]);
            }
            if (FirstChannel == 0)
            {
                Memory::Swap(Encoding.PBit[Subset][0], Encoding.PBit[Subset][1]);
            }
        }

        // Every index in order, with each anchor's top bit cut out.
        uint64 PackIndices(const FBC7Encoding& Encoding, int32 Set, int32 IndexBits)
        {
            uint64 Bits = 0;
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                Bits |= (uint64)Encoding.Index[Set][Texel] << (Texel * IndexBits);
            }

            const int32 Subsets = kModes[Encoding.Mode].Subsets;
            int32 Anchors[kMaxSubsets] = {};
            for (int32 Subset = 1; Subset < Subsets; ++Subset)
            {
                Anchors[Subset] = AnchorOf(Subsets, Encoding.Partition, Subset);
            }
            if (Anchors[1] > Anchors[2] && Subsets == 3)
            {
                Memory::Swap(Anchors[1], Anchors[2]);
            }
            for (int32 Subset = Subsets - 1; Subset >= 0; --Subset)
            {
                const uint64 Below = (1ull << (Anchors[Subset] * IndexBits + IndexBits - 1)) - 1ull;
                Bits = (Bits & Below) | ((Bits >> 1) & ~Below);
            }
            return Bits;
        }

        void PackBC7(FBC7Encoding& Encoding, uint8* OutBlock)
        {
            const FMode& Mode = kModes[Encoding.Mode];
            const bool bSplitAlpha = Mode.SecondIndexBits > 0;
            const int32 SetBits[2] =
            {
                Encoding.Selector != 0 ? Mode.SecondIndexBits : Mode.IndexBits,
                Encoding.Selector != 0 ? Mode.IndexBits : Mode.SecondIndexBits,
            };
            for (int32 Subset = 0; Subset < Mode.Subsets; ++Subset)
            {
                ClearAnchorBit(Encoding, 0, Subset, SetBits[0], 0, bSplitAlpha ? 3 : 4);
            }
            if (bSplitAlpha)
            {
                ClearAnchorBit(Encoding, 1, 0, SetBits[1], 3, 4);
            }

            FBitWriter Writer;
            Writer.Put(1ull << Encoding.Mode, Encoding.Mode + 1);
            Writer.Put((uint32)Encoding.Partition, Mode.PartitionBits);
            Writer.Put((uint32)Encoding.Rotation, Mode.RotationBits);
            Writer.Put((uint32)Encoding.Selector, Mode.SelectorBits);
            for (int32 c = 0; c < (Mode.AlphaBits > 0 ? 4 : 3); ++c)
            {
                for (int32 Subset = 0; Subset < Mode.Subsets; ++Subset)
                {
                    for (int32 End = 0; End < 2; ++End)
                    {
                        Writer.Put(Encoding.Stored[Subset][End][c], c == 3 ? Mode.AlphaBits : Mode.ColorBits);
                    }
                }
            }
            for (int32 Subset = 0; Subset < Mode.Subsets; ++Subset)
            {
                for (int32 End = 0; End < Mode.PBitsPerSubset; ++End)
                {
                    Writer.Put((uint32)Encoding.PBit[Subset][End], 1);
                }
            }

            for (int32 Pass = 0; Pass < (bSplitAlpha ? 2 : 1); ++Pass)
            {
                const int32 Set = Pass ^ Encoding.Selector;
                Writer.Put(PackIndices(Encoding, Set, SetBits[Set]), (int32)kTexelsPerBlock * SetBits[Set] - Mode.Subsets);
            }
            DEBUG_ASSERT(Writer.Position == 128);
            Memory::Memcpy(OutBlock, Writer.Words, sizeof(Writer.Words));
        }

        void DecodeBC7(const uint8* Block, uint8* OutTexels)
        {
            FBitReader Reader;
            Memory::Memcpy(Reader.Words, Block, sizeof(Reader.Words));
            const int32 ModeIndex = std::countr_zero((uint32)Block[0] | 0x100u);
            if (ModeIndex == 8)
            {
                Memory::Memzero(OutTexels, kTexelsPerBlock * 4);
                return;
            }

            const FMode& Mode = kModes[ModeIndex];
            Reader.Position = ModeIndex + 1;
            const int32 Partition = (int32)Reader.Take(Mode.PartitionBits);
            const int32 Rotation  = (int32)Reader.Take(Mode.RotationBits);
            const int32 Selector  = (int32)Reader.Take(Mode.SelectorBits);

            int32 Ends[kMaxSubsets][2][4] = {};
            const int32 Channels = Mode.AlphaBits > 0 ? 4 : 3;
            for (int32 c = 0; c < Channels; ++c)
            {
                for (int32 End = 0; End < Mode.Subsets * 2; ++End)
                {
                    Ends[End / 2][End % 2][c] = (int32)Reader.Take(c == 3 ? Mode.AlphaBits : Mode.ColorBits);
                }
            }
            for (int32 Subset = 0; Subset < Mode.Subsets; ++Subset)
            {
                int32 PBit[2] = { -1, -1 };
                for (int32 End = 0; End < Mode.PBitsPerSubset; ++End)
                {
                    PBit[End] = (int32)Reader.Take(1);
                }
                PBit[1] = Mode.PBitsPerSubset == 1 ? PBit[0] : PBit[1];
                for (int32 End = 0; End < 2; ++End)
                {
                    for (int32 c = 0; c < 4; ++c)
                    {
                        Ends[Subset][End][c] = c < Channels ? WidenEndpoint(Ends[Subset][End][c], c == 3 ? Mode.AlphaBits : Mode.ColorBits, PBit[End]) : 255;
                    }
                }
            }

            uint32 Index[2][kTexelsPerBlock];
            const int32 PassBits[2] = { Mode.IndexBits, Mode.SecondIndexBits };
            const int32 Passes = Mode.SecondIndexBits > 0 ? 2 : 1;
            for (int32 Pass = 0; Pass < Passes; ++Pass)
            {
                for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
                {
                    const int32 Subset = SubsetOf(Mode.Subsets, Partition, Texel);
                    const bool bAnchor = AnchorOf(Mode.Subsets, Partition, Subset) == Texel;
                    Index[Pass][Texel] = Reader.Take(PassBits[Pass] - (bAnchor ? 1 : 0));
                }
            }

            const int32 ColorPass = Selector;
            const int32 AlphaPass = Passes == 2 ? 1 - Selector : 0;
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                const int32 Subset = SubsetOf(Mode.Subsets, Partition, Texel);
                uint8* Out = OutTexels + Texel * 4;
                for (int32 c = 0; c < 4; ++c)
                {
                    const int32 Pass = c == 3 ? AlphaPass : ColorPass;
                    const int32 Last = (1 << PassBits[Pass]) - 1;
                    const int32 Weight = ((int32)Index[Pass][Texel] * 64 + Last / 2) / Last;
                    Out[c] = (uint8)((Ends[Subset][0][c] * (64 - Weight) + Ends[Subset][1][c] * Weight + 32) >> 6);
                }
                if (Rotation > 0)
                {
                    Memory::Swap(Out[3], Out[Rotation - 1]);
                }
            }
        }

        struct FBlock
        {
            TTexels<4> Rgba;
            bool       bOpaque;
            bool       bSolid;

            explicit FBlock(const uint8* Texels)
            {
                const VInt8 ByteMask(255);
                const VInt8 Rows[2] = { VInt8::Load(reinterpret_cast<const int32*>(Texels)), VInt8::Load(reinterpret_cast<const int32*>(Texels) + 8) };
                for (int32 Half = 0; Half < 2; ++Half)
                {
                    Rgba.C[0][Half] = ToFloat(And(Rows[Half], ByteMask));
                    Rgba.C[1][Half] = ToFloat(And(ShiftRightLogical<8>(Rows[Half]), ByteMask));
                    Rgba.C[2][Half] = ToFloat(And(ShiftRightLogical<16>(Rows[Half]), ByteMask));
                    Rgba.C[3][Half] = ToFloat(ShiftRightLogical<24>(Rows[Half]));
                }
                const VInt8 First = Permute(Rows[0], VInt8::Zero());
                bSolid  = MoveMask(And(CmpEq(Rows[0], First), CmpEq(Rows[1], First))) == 0xFF;
                bOpaque = MoveMask(CmpEq(ShiftRightLogical<24>(And(Rows[0], Rows[1])), ByteMask)) == 0xFF;
            }

            TTexels<3> Rgb() const
            {
                return { { { Rgba.C[0][0], Rgba.C[0][1] }, { Rgba.C[1][0], Rgba.C[1][1] }, { Rgba.C[2][0], Rgba.C[2][1] } } };
            }
        };

        // The spread left over between the steps of a line, as a share of the spread along it.
        constexpr float StepShareOf(int32 IndexBits)
        {
            const float Last = (float)((1 << IndexBits) - 1);
            return 1.0f / (Last * Last);
        }

        constexpr int32 kPartitions = 64;

        // Each partition's squared error split into what no line can fix and what more index steps would.
        struct LUMINA_SIMD_ALIGN32 FPartitionScores
        {
            float OffLine[kPartitions];
            float AlongLine[kPartitions];
        };

        // Hands out a mode's partitions from the lowest expected error up.
        class FPartitionQueue
        {
        public:

            FPartitionQueue(const FPartitionScores& Scores, const FMode& Mode)
                : Count(1 << Mode.PartitionBits)
            {
                const VFloat8 StepShare(StepShareOf(Mode.IndexBits));
                for (int32 First = 0; First < Count; First += 8)
                {
                    MulAdd(VFloat8::LoadAligned(&Scores.AlongLine[First]), StepShare, VFloat8::LoadAligned(&Scores.OffLine[First])).StoreAligned(&Costs[First]);
                }
            }

            int32 Take()
            {
                VFloat8 Lowest = VFloat8::LoadAligned(Costs);
                VInt8 Where = VInt8::LaneIndices();
                for (int32 First = 8; First < Count; First += 8)
                {
                    const VFloat8 Batch = VFloat8::LoadAligned(&Costs[First]);
                    Where  = Select(AsInt(CmpLt(Batch, Lowest)), VInt8::LaneIndices() + VInt8(First), Where);
                    Lowest = Min(Batch, Lowest);
                }
                const VFloat8 IsLowest = CmpEq(Lowest, VFloat8(HorizontalMin(Lowest)));
                const int32 Partition = Where[std::countr_zero((uint32)MoveMask(IsLowest) | 0x80u)];
                Costs[Partition] = FLT_MAX;
                return Partition;
            }

        private:

            LUMINA_SIMD_ALIGN32 float Costs[kPartitions];
            int32 Count;
        };

        // Rows become columns, eight by eight.
        FORCEINLINE void Transpose(VFloat8 (&M)[8])
        {
            __m256 Pairs[8];
            for (int32 i = 0; i < 4; ++i)
            {
                Pairs[i * 2 + 0] = _mm256_unpacklo_ps(M[i * 2], M[i * 2 + 1]);
                Pairs[i * 2 + 1] = _mm256_unpackhi_ps(M[i * 2], M[i * 2 + 1]);
            }
            __m256 Quads[8];
            for (int32 i = 0; i < 2; ++i)
            {
                const __m256* P = Pairs + i * 4;
                Quads[i * 4 + 0] = _mm256_shuffle_ps(P[0], P[2], _MM_SHUFFLE(1, 0, 1, 0));
                Quads[i * 4 + 1] = _mm256_shuffle_ps(P[0], P[2], _MM_SHUFFLE(3, 2, 3, 2));
                Quads[i * 4 + 2] = _mm256_shuffle_ps(P[1], P[3], _MM_SHUFFLE(1, 0, 1, 0));
                Quads[i * 4 + 3] = _mm256_shuffle_ps(P[1], P[3], _MM_SHUFFLE(3, 2, 3, 2));
            }
            for (int32 i = 0; i < 4; ++i)
            {
                M[i]     = _mm256_permute2f128_ps(Quads[i], Quads[i + 4], 0x20);
                M[i + 4] = _mm256_permute2f128_ps(Quads[i], Quads[i + 4], 0x31);
            }
        }

        // Scores partitions by how well a line through each subset would do, from sums every candidate shares.
        template<int32 N>
        class TPartitionRanker
        {
        public:

            explicit TPartitionRanker(const TTexels<N>& Texels)
            {
                TTexels<N> Centered;
                for (int32 c = 0; c < N; ++c)
                {
                    const VFloat8 Mean(HorizontalSum(Texels.C[c][0] + Texels.C[c][1]) / (float)kTexelsPerBlock);
                    Centered.C[c][0] = Texels.C[c][0] - Mean;
                    Centered.C[c][1] = Texels.C[c][1] - Mean;
                }

                for (int32 Row = 0; Row < 4; ++Row)
                {
                    RowSums[Row][0] = { VFloat8::Zero(), VFloat8::Zero() };
                }
                for (int32 Half = 0; Half < 2; ++Half)
                {
                    VFloat8 Lanes[2][8];
                    for (VFloat8& Lane : Lanes[1])
                    {
                        Lane = VFloat8::Zero();
                    }
                    auto LaneAt = [&Lanes](int32 Lane) -> VFloat8& { return Lanes[Lane >> 3][Lane & 7]; };
                    int32 Next = kFirstProduct;
                    for (int32 i = 0; i < N; ++i)
                    {
                        LaneAt(i) = Centered.C[i][Half];
                        for (int32 j = i; j < N; ++j, ++Next)
                        {
                            LaneAt(Next) = Centered.C[i][Half] * Centered.C[j][Half];
                        }
                    }
                    LaneAt(kCount) = VFloat8(1.0f);
                    Transpose(Lanes[0]);
                    Transpose(Lanes[1]);

                    for (int32 Row = 0; Row < 2; ++Row)
                    {
                        FSums* const Sums = RowSums[Half * 2 + Row];
                        for (uint32 Members = 1; Members < 16; ++Members)
                        {
                            const int32 Texel = Row * 4 + std::countr_zero(Members);
                            const FSums& Rest = Sums[Members & (Members - 1)];
                            Sums[Members] = { Rest.V[0] + Lanes[0][Texel], Rest.V[1] + Lanes[1][Texel] };
                        }
                    }
                }
            }

            FPartitionScores Score(int32 Subsets) const
            {
                FPartitionScores Out;
                LUMINA_SIMD_ALIGN32 float Whole[kMomentLanes];
                StoreWholeBlock(Whole);
                for (int32 First = 0; First < kPartitions; First += 8)
                {
                    VFloat8 Second[kMomentLanes];
                    VFloat8 Rest[kMomentLanes];
                    VFloat8 OffLine = VFloat8::Zero();
                    VFloat8 AlongLine = VFloat8::Zero();
                    Gather((Subsets == 2 ? kTwoSubsetSecond : kThreeSubsetSecond) + First, Second);
                    AddSpread(Second, OffLine, AlongLine);
                    for (int32 Lane = 0; Lane < kLanes; ++Lane)
                    {
                        Rest[Lane] = VFloat8(Whole[Lane]) - Second[Lane];
                    }
                    if (Subsets == 3)
                    {
                        VFloat8 Third[kMomentLanes];
                        Gather(kThreeSubsetThird + First, Third);
                        AddSpread(Third, OffLine, AlongLine);
                        for (int32 Lane = 0; Lane < kLanes; ++Lane)
                        {
                            Rest[Lane] -= Third[Lane];
                        }
                    }
                    AddSpread(Rest, OffLine, AlongLine);
                    OffLine.StoreAligned(&Out.OffLine[First]);
                    AlongLine.StoreAligned(&Out.AlongLine[First]);
                }
                return Out;
            }

            // Covariances over the whole block, the upper triangle row by row.
            void WholeBlockProducts(float (&Out)[N * (N + 1) / 2]) const
            {
                LUMINA_SIMD_ALIGN32 float Lanes[kMomentLanes];
                StoreWholeBlock(Lanes);
                Memory::Memcpy(Out, Lanes + kFirstProduct, sizeof(Out));
            }

        private:

            static constexpr int32 kFirstProduct = N;
            static constexpr int32 kCount = N + N * (N + 1) / 2;
            static constexpr int32 kLanes = kCount + 1;

            // Channel sums, then pairwise product sums, then the count.
            struct FSums
            {
                VFloat8 V[2];
            };

            static constexpr int32 kMomentLanes = 16;

            FORCEINLINE FSums SumsOf(uint32 Members) const
            {
                const FSums& A = RowSums[0][Members & 15];
                const FSums& B = RowSums[1][(Members >> 4) & 15];
                const FSums& C = RowSums[2][(Members >> 8) & 15];
                const FSums& D = RowSums[3][Members >> 12];
                return { (A.V[0] + B.V[0]) + (C.V[0] + D.V[0]), (A.V[1] + B.V[1]) + (C.V[1] + D.V[1]) };
            }

            void StoreWholeBlock(float* Out) const
            {
                const FSums All = SumsOf(0xFFFFu);
                All.V[0].StoreAligned(Out);
                All.V[1].StoreAligned(Out + 8);
            }

            // One register per lane, holding eight partitions side by side.
            FORCEINLINE void Gather(const uint16* Members, VFloat8 (&Out)[kMomentLanes]) const
            {
                VFloat8 Low[8];
                VFloat8 High[8];
                for (int32 i = 0; i < 8; ++i)
                {
                    const FSums Sums = SumsOf(Members[i]);
                    Low[i]  = Sums.V[0];
                    High[i] = Sums.V[1];
                }
                Transpose(Low);
                Transpose(High);
                for (int32 i = 0; i < 8; ++i)
                {
                    Out[i]     = Low[i];
                    Out[i + 8] = High[i];
                }
            }

            // Splits a subset's spread into along its best line and off it, taking the covariance's Frobenius norm for its largest eigenvalue.
            static FORCEINLINE void AddSpread(const VFloat8 (&Moments)[kMomentLanes], VFloat8& OffLine, VFloat8& AlongLine)
            {
                const VFloat8 InvCount = Reciprocal(Moments[kCount]);
                VFloat8 Trace = VFloat8::Zero();
                VFloat8 Diagonal = VFloat8::Zero();
                VFloat8 Cross = VFloat8::Zero();
                int32 Next = kFirstProduct;
                for (int32 i = 0; i < N; ++i)
                {
                    const VFloat8 Mean = Moments[i] * InvCount;
                    const VFloat8 Variance = Moments[Next++] - Mean * Moments[i];
                    Trace += Variance;
                    Diagonal = MulAdd(Variance, Variance, Diagonal);
                    for (int32 j = i + 1; j < N; ++j)
                    {
                        const VFloat8 Covariance = Moments[Next++] - Mean * Moments[j];
                        Cross = MulAdd(Covariance, Covariance, Cross);
                    }
                }
                const VFloat8 Along = Sqrt(Diagonal + Cross + Cross);
                AlongLine += Along;
                OffLine += Trace - Along;
            }

            // Sums over every combination of each row's four texels.
            FSums RowSums[4][16];
        };

        void StoreIndices(const VFloat8 (&Index)[2], uint8* Out)
        {
            LUMINA_SIMD_ALIGN32 int32 Wide[kTexelsPerBlock];
            ToInt(Index[0]).StoreAligned(Wide);
            ToInt(Index[1]).StoreAligned(Wide + 8);
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                Out[Texel] = (uint8)Wide[Texel];
            }
        }

        EPBits PBitsOf(int32 ModeIndex, bool bOpaque)
        {
            switch (kModes[ModeIndex].PBitsPerSubset)
            {
            case 0:  return EPBits::None;
            case 1:  return EPBits::Shared;
            // Mode 6 stores alpha in its low bits too, so an opaque block has to set both to decode as exactly 255.
            default: return ModeIndex == 6 && bOpaque ? EPBits::BothSet : EPBits::Unique;
            }
        }

        // Three channels means the block is opaque.
        template<int32 N>
        void TryPartition(const TTexels<N>& Texels, int32 ModeIndex, int32 Partition, const FEffortSettings& Settings, FBC7Encoding& Best)
        {
            const FMode& Mode = kModes[ModeIndex];
            const FLineFormat Format{ Mode.ColorBits, PBitsOf(ModeIndex, N == 3), (float)((1 << Mode.IndexBits) - 1) };

            TLine<N> Lines[kMaxSubsets];
            VFloat8 Index[2] = { VFloat8::Zero(), VFloat8::Zero() };
            float Error = 0.0f;
            for (int32 Subset = 0; Subset < Mode.Subsets; ++Subset)
            {
                const FTexelMask Mask(SubsetTexels(Mode.Subsets, Partition, Subset));
                Lines[Subset] = EncodeLine(Texels, Mask, Format, Settings);
                Error += Lines[Subset].Error;
                if (Error >= Best.Error)
                {
                    return;
                }
                Index[0] = Or(Index[0], And(Mask.M[0], Lines[Subset].Index[0]));
                Index[1] = Or(Index[1], And(Mask.M[1], Lines[Subset].Index[1]));
            }

            Best.Error     = Error;
            Best.Mode      = ModeIndex;
            Best.Partition = Partition;
            Best.Rotation  = 0;
            Best.Selector  = 0;
            StoreIndices(Index, Best.Index[0]);
            for (int32 Subset = 0; Subset < Mode.Subsets; ++Subset)
            {
                for (int32 End = 0; End < 2; ++End)
                {
                    Best.PBit[Subset][End] = Lines[Subset].PBit[End];
                    // Only an opaque mode 6 block encodes three channels into a mode that stores alpha.
                    Best.Stored[Subset][End][3] = 127;
                    for (int32 c = 0; c < N; ++c)
                    {
                        Best.Stored[Subset][End][c] = Lines[Subset].Stored[End][c];
                    }
                }
            }
        }

        // Modes 4 and 5, which index one channel on its own. Rotation picks which, with 0 for alpha.
        void TryRotation(const FBlock& Block, int32 ModeIndex, int32 Rotation, int32 Selector, const FEffortSettings& Settings, FBC7Encoding& Best)
        {
            const FMode& Mode = kModes[ModeIndex];
            const int32 Alone = Rotation == 0 ? 3 : Rotation - 1;
            TTexels<3> Together;
            TTexels<1> Single;
            for (int32 Half = 0; Half < 2; ++Half)
            {
                Single.C[0][Half] = Block.Rgba.C[Alone][Half];
                for (int32 c = 0; c < 3; ++c)
                {
                    Together.C[c][Half] = Block.Rgba.C[c == Alone ? 3 : c][Half];
                }
            }

            const int32 ColorIndexBits = Selector != 0 ? Mode.SecondIndexBits : Mode.IndexBits;
            const int32 AloneIndexBits = Selector != 0 ? Mode.IndexBits : Mode.SecondIndexBits;
            const FTexelMask Mask(0xFFFFu);
            const TLine<3> Color = EncodeLine(Together, Mask, { Mode.ColorBits, EPBits::None, (float)((1 << ColorIndexBits) - 1) }, Settings);
            if (Color.Error >= Best.Error)
            {
                return;
            }
            const TLine<1> Other = EncodeLine(Single, Mask, { Mode.AlphaBits, EPBits::None, (float)((1 << AloneIndexBits) - 1) }, Settings);
            if (Color.Error + Other.Error >= Best.Error)
            {
                return;
            }

            Best.Error     = Color.Error + Other.Error;
            Best.Mode      = ModeIndex;
            Best.Partition = 0;
            Best.Rotation  = Rotation;
            Best.Selector  = Selector;
            for (int32 End = 0; End < 2; ++End)
            {
                for (int32 c = 0; c < 3; ++c)
                {
                    Best.Stored[0][End][c] = Color.Stored[End][c];
                }
                Best.Stored[0][End][3] = Other.Stored[End][0];
            }
            StoreIndices(Color.Index, Best.Index[0]);
            StoreIndices(Other.Index, Best.Index[1]);
        }

        // The squared error no line can fix once one channel is indexed on its own.
        float OffLineWithRotation(const float (&Covariance)[10], int32 Rotation)
        {
            constexpr int32 kProductAt[4][4] = { { 0, 1, 2, 3 }, { 1, 4, 5, 6 }, { 2, 5, 7, 8 }, { 3, 6, 8, 9 } };
            const int32 Alone = Rotation == 0 ? 3 : Rotation - 1;
            float Trace = 0.0f;
            float NormSquared = 0.0f;
            for (int32 i = 0; i < 4; ++i)
            {
                for (int32 j = 0; j < 4; ++j)
                {
                    const float Value = i == Alone || j == Alone ? 0.0f : Covariance[kProductAt[i][j]];
                    Trace += i == j ? Value : 0.0f;
                    NormSquared += Value * Value;
                }
            }
            return Trace - Math::Sqrt(NormSquared);
        }

        // Tries a mode's most promising partitions, passing over any that already lose on the error no line can fix.
        template<int32 N>
        void TryPartitions(const TTexels<N>& Texels, int32 ModeIndex, int32 Wanted, const FPartitionScores& Scores, const FEffortSettings& Settings, FBC7Encoding& Best)
        {
            FPartitionQueue Queue(Scores, kModes[ModeIndex]);
            for (int32 Place = 0; Place < Wanted && Best.Error > Settings.GoodEnough; ++Place)
            {
                const int32 Partition = Queue.Take();
                if (Scores.OffLine[Partition] < Best.Error)
                {
                    TryPartition(Texels, ModeIndex, Partition, Settings, Best);
                }
            }
        }

        // Mode 5's 7 bit endpoints reach every 8 bit value at its second index, so a flat block is exact.
        void EncodeSolidBC7(const uint8* Texel, FBC7Encoding& Out)
        {
            const FQuantizer& Quantizer = QuantizerFor(7, -1);
            Out.Mode = 5;
            for (int32 c = 0; c < 3; ++c)
            {
                const int32 Near = Quantizer.Stored[Texel[c]];
                const int32 Off  = Texel[c] - Quantizer.Value[Texel[c]];
                Out.Stored[0][0][c] = (uint8)Near;
                Out.Stored[0][1][c] = (uint8)(Near + (Off > 0 ? 1 : Off < 0 ? -1 : 0));
            }
            Out.Stored[0][0][3] = Out.Stored[0][1][3] = Texel[3];
            for (uint8& Index : Out.Index[0])
            {
                Index = 1;
            }
        }

        void TryRotations(const FBlock& Block, const TPartitionRanker<4>& Ranker, uint32 AllowedModes, const FEffortSettings& Settings, FBC7Encoding& Best)
        {
            struct FLayout
            {
                int32 Mode;
                int32 Selector;
            };
            constexpr FLayout kLayouts[] = { { 4, 0 }, { 4, 1 }, { 5, 0 } };

            float Covariance[10];
            Ranker.WholeBlockProducts(Covariance);
            for (int32 Rotation = 0; Rotation < 4; ++Rotation)
            {
                const float OffLine = OffLineWithRotation(Covariance, Rotation);
                for (const FLayout& Layout : kLayouts)
                {
                    if ((AllowedModes & (1u << Layout.Mode)) != 0 && Best.Error > Settings.GoodEnough && OffLine < Best.Error)
                    {
                        TryRotation(Block, Layout.Mode, Rotation, Layout.Selector, Settings, Best);
                    }
                }
            }
        }

        // Encodes the winner again with its endpoints nudged.
        template<int32 N>
        void Polish(const FBlock& Block, const TTexels<N>& Texels, const FEffortSettings& Settings, FBC7Encoding& Best)
        {
            if (Settings.PolishRounds == 0 || Best.Error <= Settings.GoodEnough)
            {
                return;
            }
            FEffortSettings Careful = Settings;
            Careful.NudgeRounds = Settings.PolishRounds;
            Careful.bEveryPBit  = true;
            if (kModes[Best.Mode].RotationBits > 0)
            {
                TryRotation(Block, Best.Mode, Best.Rotation, Best.Selector, Careful, Best);
            }
            else
            {
                TryPartition(Texels, Best.Mode, Best.Partition, Careful, Best);
            }
        }

        void EncodeBC7(const uint8* Texels, const FEffortSettings& Settings, uint8* OutBlock)
        {
            const FBlock Block(Texels);
            FBC7Encoding Best;
            if (Block.bSolid)
            {
                EncodeSolidBC7(Texels, Best);
                PackBC7(Best, OutBlock);
                return;
            }

            const uint32 Modes = Block.bOpaque ? Settings.OpaqueModes : Settings.AlphaModes;
            auto MayTry = [&](uint32 Wanted) { return (Modes & Wanted) != 0 && Best.Error > Settings.GoodEnough; };
            if (Block.bOpaque)
            {
                const TTexels<3> Rgb = Block.Rgb();
                TryPartition(Rgb, 6, 0, Settings, Best);
                if (MayTry(ModeBits({ 0, 1, 2, 3 })))
                {
                    const TPartitionRanker<3> Ranker(Rgb);
                    if (MayTry(ModeBits({ 1, 3 })))
                    {
                        const FPartitionScores Scores = Ranker.Score(2);
                        TryPartitions(Rgb, 1, (Modes & ModeBits({ 1 })) != 0 ? Settings.TwoSubsetPartitions : 0, Scores, Settings, Best);
                        TryPartitions(Rgb, 3, (Modes & ModeBits({ 3 })) != 0 ? Settings.TwoSubsetPartitions : 0, Scores, Settings, Best);
                    }
                    if (MayTry(ModeBits({ 0, 2 })))
                    {
                        const FPartitionScores Scores = Ranker.Score(3);
                        TryPartitions(Rgb, 2, (Modes & ModeBits({ 2 })) != 0 ? Settings.ThreeSubsetPartitions : 0, Scores, Settings, Best);
                        TryPartitions(Rgb, 0, (Modes & ModeBits({ 0 })) != 0 ? Settings.ThreeSubsetPartitions : 0, Scores, Settings, Best);
                    }
                }
                if (MayTry(ModeBits({ 4, 5 })))
                {
                    TryRotations(Block, TPartitionRanker<4>(Block.Rgba), Modes, Settings, Best);
                }
                Polish(Block, Rgb, Settings, Best);
            }
            else
            {
                TryPartition(Block.Rgba, 6, 0, Settings, Best);
                if (MayTry(ModeBits({ 4, 5, 7 })))
                {
                    const TPartitionRanker<4> Ranker(Block.Rgba);
                    TryRotations(Block, Ranker, Modes, Settings, Best);
                    if (MayTry(ModeBits({ 7 })))
                    {
                        TryPartitions(Block.Rgba, 7, Settings.TwoSubsetPartitions, Ranker.Score(2), Settings, Best);
                    }
                }
                Polish(Block, Block.Rgba, Settings, Best);
            }
            PackBC7(Best, OutBlock);
        }

        constexpr int32 kBC1Top[3] = { 31, 63, 31 };

        constexpr int32 WidenBC1(int32 Stored, int32 Channel)
        {
            return Widen(Stored, Channel == 1 ? 6 : 5);
        }

        FEndpoints QuantizeBC1(const FEndpoints& Ideal, TLine<3>& Out)
        {
            FEndpoints Ends;
            for (int32 End = 0; End < 2; ++End)
            {
                Out.PBit[End] = -1;
                for (int32 c = 0; c < 3; ++c)
                {
                    const FQuantizer& Quantizer = QuantizerFor(c == 1 ? 6 : 5, -1);
                    const int32 Wanted = (int32)(Ideal.V[End][c] + 0.5f);
                    Out.Stored[End][c] = Quantizer.Stored[Wanted];
                    Ends.V[End][c] = (float)Quantizer.Value[Wanted];
                }
            }
            return Ends;
        }

        // Endpoints a third of the way between which lands nearest the color, which 5 and 6 bits alone would miss.
        void AimBC1AtColor(const float (&Color)[3], TLine<3>& Out)
        {
            for (int32 c = 0; c < 3; ++c)
            {
                const int32 Near = QuantizerFor(c == 1 ? 6 : 5, -1).Stored[(int32)(Color[c] + 0.5f)];
                float BestError = FLT_MAX;
                for (int32 Start = Math::Max(Near - 1, 0); Start <= Math::Min(Near + 1, kBC1Top[c]); ++Start)
                {
                    for (int32 End = Math::Max(Near - 2, 0); End <= Math::Min(Near + 2, kBC1Top[c]); ++End)
                    {
                        const float Value = (float)(WidenBC1(Start, c) * 2 + WidenBC1(End, c)) / 3.0f;
                        const float Error = Math::Abs(Value - Color[c]);
                        if (Error < BestError)
                        {
                            BestError = Error;
                            Out.Stored[0][c] = (uint8)Start;
                            Out.Stored[1][c] = (uint8)End;
                        }
                    }
                }
            }
            for (int32 End = 0; End < 2; ++End)
            {
                Out.PBit[End] = -1;
                for (int32 c = 0; c < 3; ++c)
                {
                    Out.Ends.V[End][c] = (float)WidenBC1(Out.Stored[End][c], c);
                }
            }
        }

        void PackBC1(const TLine<3>& Line, uint8* OutBlock)
        {
            // The format's index order for the steps from the first endpoint to the second.
            constexpr uint32 kOrder[4] = { 0, 2, 3, 1 };
            uint16 Colors[2];
            for (int32 End = 0; End < 2; ++End)
            {
                Colors[End] = (uint16)((Line.Stored[End][0] << 11) | (Line.Stored[End][1] << 5) | Line.Stored[End][2]);
            }

            uint32 Bits = 0;
            if (Colors[0] != Colors[1])
            {
                uint8 Index[kTexelsPerBlock];
                StoreIndices(Line.Index, Index);
                for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
                {
                    Bits |= kOrder[Index[Texel]] << (Texel * 2);
                }
                // Only a larger first color selects the four color palette.
                if (Colors[0] < Colors[1])
                {
                    Memory::Swap(Colors[0], Colors[1]);
                    Bits ^= 0x55555555u;
                }
            }
            Memory::Memcpy(OutBlock, Colors, sizeof(Colors));
            Memory::Memcpy(OutBlock + sizeof(Colors), &Bits, sizeof(Bits));
        }

        void DecodeBC1(const uint8* Block, uint8* OutTexels)
        {
            uint16 Colors[2];
            uint32 Bits;
            Memory::Memcpy(Colors, Block, sizeof(Colors));
            Memory::Memcpy(&Bits, Block + sizeof(Colors), sizeof(Bits));

            uint8 Palette[4][4];
            const bool bFourColors = Colors[0] > Colors[1];
            for (int32 c = 0; c < 3; ++c)
            {
                const int32 Shift = c == 0 ? 11 : c == 1 ? 5 : 0;
                const int32 A = WidenBC1((Colors[0] >> Shift) & kBC1Top[c], c);
                const int32 B = WidenBC1((Colors[1] >> Shift) & kBC1Top[c], c);
                Palette[0][c] = (uint8)A;
                Palette[1][c] = (uint8)B;
                Palette[2][c] = (uint8)(bFourColors ? (A * 2 + B + 1) / 3 : (A + B + 1) / 2);
                Palette[3][c] = (uint8)(bFourColors ? (A + B * 2 + 1) / 3 : 0);
            }
            Palette[0][3] = Palette[1][3] = Palette[2][3] = 255;
            Palette[3][3] = bFourColors ? 255 : 0;
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                Memory::Memcpy(OutTexels + Texel * 4, Palette[(Bits >> (Texel * 2)) & 3], 4);
            }
        }

        // BC4 decodes to these eight values, kept unrounded because hardware interpolates at higher precision.
        void BC4Palette(int32 E0, int32 E1, float (&Out)[8])
        {
            Out[0] = float(E0);
            Out[1] = float(E1);
            if (E0 > E1)
            {
                for (int32 i = 1; i <= 6; ++i)
                {
                    Out[i + 1] = float((7 - i) * E0 + i * E1) / 7.0f;
                }
                return;
            }

            for (int32 i = 1; i <= 4; ++i)
            {
                Out[i + 1] = float((5 - i) * E0 + i * E1) / 5.0f;
            }
            Out[6] = 0.0f;
            Out[7] = 255.0f;
        }

        float FitBC4Indices(const float* Values, int32 E0, int32 E1, uint8 (&Indices)[kTexelsPerBlock])
        {
            float Palette[8];
            BC4Palette(E0, E1, Palette);

            float Error = 0.0f;
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                float BestError = FLT_MAX;
                for (uint8 Index = 0; Index < 8; ++Index)
                {
                    const float Delta = Values[Texel] - Palette[Index];
                    if (Delta * Delta < BestError)
                    {
                        BestError = Delta * Delta;
                        Indices[Texel] = Index;
                    }
                }
                Error += BestError;
            }
            return Error;
        }

        void DecodeBC4(const uint8* Block, uint8* OutTexels, int32 Channel)
        {
            float Palette[8];
            BC4Palette(Block[0], Block[1], Palette);
            uint64 Bits = 0;
            Memory::Memcpy(&Bits, Block + 2, 6);
            for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
            {
                OutTexels[Texel * 4 + Channel] = (uint8)Math::RoundToInt(Palette[(Bits >> (Texel * 3)) & 7]);
            }
        }
    }

    void EncodeBC7Block(const uint8* Texels, EEffort Effort, uint8* OutBlock)
    {
        EncodeBC7(Texels, SettingsFor(Effort), OutBlock);
    }

    void EncodeBC1Block(const uint8* Texels, EEffort Effort, uint8* OutBlock)
    {
        const FEffortSettings& Settings = SettingsFor(Effort);
        const TTexels<3> Rgb = FBlock(Texels).Rgb();
        const FTexelMask Mask(0xFFFFu);
        constexpr float kLast = 3.0f;

        TLine<3> Best;
        float Mean[3];
        for (int32 c = 0; c < 3; ++c)
        {
            Mean[c] = HorizontalSum(Rgb.C[c][0] + Rgb.C[c][1]) / (float)kTexelsPerBlock;
        }
        AimBC1AtColor(Mean, Best);
        Best.Error = FitIndices<FBC1Blend>(Rgb, Mask, Best.Ends, kLast, Best.Index);

        FEndpoints Ideal = FindLine(Rgb, Mask);
        for (int32 Pass = 0; Pass <= Settings.Refinements; ++Pass)
        {
            TLine<3> Trial;
            Trial.Ends  = QuantizeBC1(Ideal, Trial);
            Trial.Error = FitIndices<FBC1Blend>(Rgb, Mask, Trial.Ends, kLast, Trial.Index);
            const bool bImproved = Trial.Error < Best.Error;
            if (bImproved)
            {
                Best = Trial;
            }
            if ((!bImproved && Pass > 0) || !SolveEndpoints<FBC1Blend>(Rgb, Mask, Trial.Index, kLast, Ideal))
            {
                break;
            }
        }
        if (Effort != EEffort::Fast)
        {
            NudgeEndpoints<FBC1Blend>(Rgb, Mask, kBC1Top, kLast, 1 + Settings.NudgeRounds * 2, [](int32 Stored, int32 Channel, int32) { return WidenBC1(Stored, Channel); }, Best);
        }
        PackBC1(Best, OutBlock);
    }

    void EncodeBC4Block(const float* Values, EEffort Effort, uint8* OutBlock)
    {
        const int32 SearchRadius = SettingsFor(Effort).BC4SearchRadius;
        float Lo = 255.0f, Hi = 0.0f;
        float InnerLo = 255.0f, InnerHi = 0.0f;
        for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
        {
            const float Value = Values[Texel];
            Lo = Math::Min(Lo, Value);
            Hi = Math::Max(Hi, Value);
            if (Value > 0.5f && Value < 254.5f)
            {
                InnerLo = Math::Min(InnerLo, Value);
                InnerHi = Math::Max(InnerHi, Value);
            }
        }

        int32 BestE0 = 0, BestE1 = 0;
        uint8 BestIndices[kTexelsPerBlock] = {};
        float BestError = FLT_MAX;
        auto Try = [&](int32 E0, int32 E1)
        {
            E0 = Math::Clamp(E0, 0, 255);
            E1 = Math::Clamp(E1, 0, 255);
            uint8 Indices[kTexelsPerBlock];
            const float Error = FitBC4Indices(Values, E0, E1, Indices);
            if (Error < BestError)
            {
                BestError = Error;
                BestE0 = E0;
                BestE1 = E1;
                Memory::Memcpy(BestIndices, Indices, sizeof(Indices));
            }
        };

        const int32 HiQ = Math::RoundToInt(Hi);
        const int32 LoQ = Math::RoundToInt(Lo);
        for (int32 D0 = -SearchRadius; D0 <= SearchRadius; ++D0)
        {
            for (int32 D1 = -SearchRadius; D1 <= SearchRadius; ++D1)
            {
                if (HiQ + D0 > LoQ + D1)
                {
                    Try(HiQ + D0, LoQ + D1);
                }
            }
        }

        // The six-value mode, which decodes a flat block exactly and gets pure black and white for free.
        Try(LoQ, HiQ);
        if (InnerLo <= InnerHi)
        {
            Try(Math::RoundToInt(InnerLo), Math::RoundToInt(InnerHi));
        }

        OutBlock[0] = (uint8)BestE0;
        OutBlock[1] = (uint8)BestE1;
        uint64 Bits = 0;
        for (int32 Texel = 0; Texel < (int32)kTexelsPerBlock; ++Texel)
        {
            Bits |= uint64(BestIndices[Texel]) << (Texel * 3);
        }
        Memory::Memcpy(OutBlock + 2, &Bits, 6);
    }

    TVector<uint8> Encode(EFormat Format, const uint8* Texels, uint32 Width, uint32 Height, EEffort Effort)
    {
        const bool bBC1 = Format == EFormat::BC1_UNORM || Format == EFormat::BC1_UNORM_SRGB;
        DEBUG_ASSERT(bBC1 || Format == EFormat::BC7_UNORM || Format == EFormat::BC7_UNORM_SRGB);

        const uint32 BlockBytes = bBC1 ? 8u : 16u;
        const uint32 BlocksX = (Width + kBlockSide - 1) / kBlockSide;
        const uint32 BlocksY = (Height + kBlockSide - 1) / kBlockSide;
        TVector<uint8> Out(IntCastChecked<int32>(static_cast<int64>(BlocksX) * BlocksY * BlockBytes));

        constexpr uint32 kMinBlocksPerTask = 64;
        const uint32 RowsPerTask = Math::Max(1u, kMinBlocksPerTask / BlocksX);
        Jobs::ParallelForOrSerial(BlocksY, RowsPerTask * 2, [&](uint32 By)
        {
            uint8 Block[kTexelsPerBlock * 4];
            for (uint32 Bx = 0; Bx < BlocksX; ++Bx)
            {
                for (uint32 Texel = 0; Texel < kTexelsPerBlock; ++Texel)
                {
                    const uint32 X = Math::Min(Bx * kBlockSide + Texel % kBlockSide, Width - 1);
                    const uint32 Y = Math::Min(By * kBlockSide + Texel / kBlockSide, Height - 1);
                    Memory::Memcpy(&Block[Texel * 4], Texels + (static_cast<uint64>(Y) * Width + X) * 4, 4);
                }
                uint8* const Target = Out.GetData() + (static_cast<uint64>(By) * BlocksX + Bx) * BlockBytes;
                bBC1 ? EncodeBC1Block(Block, Effort, Target) : EncodeBC7Block(Block, Effort, Target);
            }
        }, RowsPerTask);
        return Out;
    }

    bool DecodeBlock(EFormat Format, const uint8* Block, uint8* OutTexels)
    {
        switch (Format)
        {
        case EFormat::BC1_UNORM:
        case EFormat::BC1_UNORM_SRGB:
            DecodeBC1(Block, OutTexels);
            return true;
        case EFormat::BC7_UNORM:
        case EFormat::BC7_UNORM_SRGB:
            DecodeBC7(Block, OutTexels);
            return true;
        case EFormat::BC4_UNORM:
        case EFormat::BC5_UNORM:
            for (uint32 Texel = 0; Texel < kTexelsPerBlock; ++Texel)
            {
                OutTexels[Texel * 4 + 1] = OutTexels[Texel * 4 + 2] = 0;
                OutTexels[Texel * 4 + 3] = 255;
            }
            DecodeBC4(Block, OutTexels, 0);
            if (Format == EFormat::BC5_UNORM)
            {
                DecodeBC4(Block + 8, OutTexels, 1);
            }
            return true;
        default:
            return false;
        }
    }
}
