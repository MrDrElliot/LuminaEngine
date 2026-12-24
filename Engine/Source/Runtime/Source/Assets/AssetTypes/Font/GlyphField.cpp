#include "RuntimePCH.h"
#include "GlyphField.h"

#include "Core/Math/SIMD/VFloat8.h"
#include "Core/Math/SIMD/VInt8.h"
#include "GlyphOutline.h"

#include <bit>
#include <cfloat>

namespace Lumina
{
    namespace
    {
        using namespace SIMD;

        constexpr int32 kLanes    = VFloat8::Width;
        constexpr int32 kChannels = 3;

        // Every cell between four texels is checked at this many points each way.
        constexpr int32 kChecks   = 4;

        // How far on the wrong side of the edge, in texels, a point may read before it counts as wrong.
        constexpr float kWrongBy  = 0.1f;

        // Two distances this close belong to the corner that both strokes share.
        constexpr float kSameDistance = 1e-3f;

        VFloat8 Median(VFloat8 A, VFloat8 B, VFloat8 C) { return Max(Min(A, B), Min(Max(A, B), C)); }

        VFloat8 Lerp(VFloat8 A, VFloat8 B, VFloat8 T) { return MulAdd(B - A, T, A); }

        VFloat8 WithSign(VFloat8 Magnitude, VFloat8 Sign)
        {
            const VFloat8 SignBit(-0.0f);
            return Or(AndNot(SignBit, Magnitude), And(SignBit, Sign));
        }

        struct FTexelRect
        {
            int32 MinX;
            int32 MinY;
            int32 MaxX;
            int32 MaxY;
        };

        class FFieldBuilder
        {
        public:

            FFieldBuilder(const FGlyphOutline& InOutline, const FVector2& InOrigin, int32 InWidth, int32 InHeight, float Range)
                : Outline(InOutline)
                , Origin(InOrigin)
                , Width(InWidth)
                , Height(InHeight)
                , Stride(Math::AlignUp(InWidth, kLanes))
                , HalfRange(Range * 0.5f)
                , Reach(HalfRange + 2.0f)
            {
                const int32 PlaneSize = Stride * Height + kLanes;
                Storage.SetNum(PlaneSize * kNumPlanes, 0.0f);
                for (int32 i = 0; i < kNumPlanes; ++i)
                {
                    Planes[i] = Storage.GetData() + i * PlaneSize;
                }
            }

            void Build(uint8* Texels)
            {
                Clear();
                for (const FGlyphOutline::FStroke& Stroke : Outline.Strokes)
                {
                    const FTexelRect Rect = Measure(Stroke);
                    AddToChannels(Stroke, Rect);
                }
                Resolve();
                FixFalseEdges();
                Write(Texels);
            }

        private:

            struct FChannel
            {
                float* Squared;
                float* Slant;
                float* Nearest;
                float* Inside;
                float* Outside;
            };

            enum EPlane : int32
            {
                StrokeSquared,
                StrokeSide,
                TrueSquared,
                Value,
                Alpha      = Value + kChannels,
                Channel,
                kNumPlanes = Channel + kChannels * 5,
            };

            FChannel ChannelPlanes(int32 Index) const
            {
                float* const* First = &Planes[Channel + Index * 5];
                return { First[0], First[1], First[2], First[3], First[4] };
            }

            void Clear()
            {
                const VFloat8 Far(Reach);
                const VFloat8 FarSquared(Reach * Reach);
                for (int32 i = 0; i < Stride * Height; i += kLanes)
                {
                    FarSquared.Store(Planes[TrueSquared] + i);
                    for (int32 c = 0; c < kChannels; ++c)
                    {
                        const FChannel Best = ChannelPlanes(c);
                        FarSquared.Store(Best.Squared + i);
                        VFloat8(1.0f).Store(Best.Slant + i);
                        Far.Store(Best.Inside + i);
                        (-Far).Store(Best.Outside + i);
                    }
                }
            }

            FTexelRect RectAround(const FVector2& Min, const FVector2& Max) const
            {
                const auto ToTexel = [](float At, int32 Num) { return Math::Clamp(static_cast<int32>(Math::Floor(At)), 0, Num); };
                FTexelRect Rect;
                Rect.MinX = ToTexel(Min.x - Origin.x - Reach, Width) / kLanes * kLanes;
                Rect.MinY = ToTexel(Min.y - Origin.y - Reach, Height);
                Rect.MaxX = ToTexel(Max.x - Origin.x + Reach + 1.0f, Width);
                Rect.MaxY = ToTexel(Max.y - Origin.y + Reach + 1.0f, Height);
                return Rect;
            }

            VFloat8 ColumnsFrom(int32 X) const
            {
                return VFloat8(Origin.x + static_cast<float>(X)) + VFloat8(0.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f, 6.5f, 7.5f);
            }

            float RowAt(int32 Y) const { return Origin.y + static_cast<float>(Y) + 0.5f; }

            // Finds how far every texel around a stroke is from it, and on which side.
            FTexelRect Measure(const FGlyphOutline::FStroke& Stroke)
            {
                const FGlyphOutline::FSegment* Segments = &Outline.Boundary[Stroke.First];
                FVector2 StrokeMin(FLT_MAX);
                FVector2 StrokeMax(-FLT_MAX);
                for (int32 i = 0; i < Stroke.Num; ++i)
                {
                    StrokeMin = Math::Min(StrokeMin, Math::Min(Segments[i].Start, Segments[i].End));
                    StrokeMax = Math::Max(StrokeMax, Math::Max(Segments[i].Start, Segments[i].End));
                }

                const FTexelRect StrokeRect = RectAround(StrokeMin, StrokeMax);
                const VFloat8 FarSquared(Reach * Reach);
                for (int32 Y = StrokeRect.MinY; Y < StrokeRect.MaxY; ++Y)
                {
                    for (int32 X = StrokeRect.MinX; X < StrokeRect.MaxX; X += kLanes)
                    {
                        FarSquared.Store(Planes[StrokeSquared] + Y * Stride + X);
                    }
                }

                for (int32 i = 0; i < Stroke.Num; ++i)
                {
                    const FGlyphOutline::FSegment& Segment = Segments[i];
                    const FVector2   Along = Segment.End - Segment.Start;
                    const FTexelRect Rect  = RectAround(Math::Min(Segment.Start, Segment.End), Math::Max(Segment.Start, Segment.End));
                    const VFloat8 AlongX(Along.x);
                    const VFloat8 AlongY(Along.y);
                    const VFloat8 PerLength(1.0f / Math::LengthSquared(Along));
                    for (int32 Y = Rect.MinY; Y < Rect.MaxY; ++Y)
                    {
                        const VFloat8 FromY(RowAt(Y) - Segment.Start.y);
                        float* Squared = Planes[StrokeSquared] + Y * Stride;
                        float* Side    = Planes[StrokeSide] + Y * Stride;
                        for (int32 X = Rect.MinX; X < Rect.MaxX; X += kLanes)
                        {
                            const VFloat8 FromX = ColumnsFrom(X) - VFloat8(Segment.Start.x);
                            const VFloat8 T     = Max(VFloat8::Zero(), Min(VFloat8(1.0f), (FromX * AlongX + FromY * AlongY) * PerLength));
                            const VFloat8 OffX  = FromX - AlongX * T;
                            const VFloat8 OffY  = FromY - AlongY * T;
                            const VFloat8 Found = OffX * OffX + OffY * OffY;
                            const VFloat8 Best  = VFloat8::Load(Squared + X);
                            const VFloat8 Nearer = CmpLt(Found, Best);
                            Min(Found, Best).Store(Squared + X);
                            Select(Nearer, AlongX * FromY - AlongY * FromX, VFloat8::Load(Side + X)).Store(Side + X);
                        }
                    }
                }
                return StrokeRect;
            }

            // One end of a stroke, whose line runs on past it as if there were no corner.
            struct FEnd
            {
                VFloat8 X;
                VFloat8 Y;
                VFloat8 OutX;
                VFloat8 OutY;
                VFloat8 BisectorX;
                VFloat8 BisectorY;
                VFloat8 LeftOfOut;
            };

            static FEnd MakeEnd(const FVector2& Point, const FVector2& Out, const FVector2& Bisector, float LeftOfOut)
            {
                return { VFloat8(Point.x), VFloat8(Point.y), VFloat8(Out.x), VFloat8(Out.y), VFloat8(Bisector.x), VFloat8(Bisector.y), VFloat8(LeftOfOut) };
            }

            void AddToChannels(const FGlyphOutline::FStroke& Stroke, const FTexelRect& Rect)
            {
                const FGlyphOutline::FSegment& First = Outline.Boundary[Stroke.First];
                const FGlyphOutline::FSegment& Last  = Outline.Boundary[Stroke.First + Stroke.Num - 1];
                const FEnd Ends[2] =
                {
                    MakeEnd(First.Start, -First.StartDirection, -Stroke.StartBisector, -1.0f),
                    MakeEnd(Last.End, Last.EndDirection, Stroke.EndBisector, 1.0f),
                };

                const VFloat8 FarSquared(Reach * Reach);
                const VFloat8 Same(kSameDistance);
                for (int32 Y = Rect.MinY; Y < Rect.MaxY; ++Y)
                {
                    const VFloat8 AtY(RowAt(Y));
                    for (int32 X = Rect.MinX; X < Rect.MaxX; X += kLanes)
                    {
                        const int32   At      = Y * Stride + X;
                        const VFloat8 Squared = VFloat8::Load(Planes[StrokeSquared] + At);
                        const VFloat8 InReach = CmpLt(Squared, FarSquared);
                        if (None(InReach))
                        {
                            continue;
                        }

                        const VFloat8 AtX      = ColumnsFrom(X);
                        const VFloat8 Distance = Sqrt(Squared);
                        VFloat8 Nearest = WithSign(Distance, VFloat8::Load(Planes[StrokeSide] + At));
                        VFloat8 Slant   = VFloat8::Zero();
                        VFloat8 Inside(Reach);
                        VFloat8 Outside(-Reach);
                        if (Stroke.bHasEnds)
                        {
                            for (const FEnd& End : Ends)
                            {
                                const VFloat8 FromX  = AtX - End.X;
                                const VFloat8 FromY  = AtY - End.Y;
                                const VFloat8 Beyond = FromX * End.OutX + FromY * End.OutY;
                                const VFloat8 Past   = And(InReach, CmpGt(Beyond, VFloat8::Zero()));
                                if (None(Past))
                                {
                                    continue;
                                }

                                const VFloat8 ToLine  = (End.OutX * FromY - End.OutY * FromX) * End.LeftOfOut;
                                const VFloat8 ToPoint = Sqrt(FromX * FromX + FromY * FromY);
                                const VFloat8 IsNearest = And(Past, CmpLe(ToPoint, Distance + Same));
                                Nearest = Select(IsNearest, ToLine, Nearest);
                                Slant   = Select(IsNearest, Beyond / Max(ToPoint, Same), Slant);

                                const VFloat8 OwnSide = CmpLt(FromX * End.BisectorX + FromY * End.BisectorY, VFloat8::Zero());
                                const VFloat8 Counts  = And(And(Past, OwnSide), CmpLt(Abs(ToLine), Distance));
                                const VFloat8 IsLeft  = CmpGe(ToLine, VFloat8::Zero());
                                Inside  = Select(And(Counts, IsLeft), Min(Inside, ToLine), Inside);
                                Outside = Select(AndNot(IsLeft, Counts), Max(Outside, ToLine), Outside);
                            }
                        }

                        Min(Squared, VFloat8::Load(Planes[TrueSquared] + At)).Store(Planes[TrueSquared] + At);
                        for (int32 c = 0; c < kChannels; ++c)
                        {
                            if ((Stroke.Channels >> c & 1) == 0)
                            {
                                continue;
                            }

                            const FChannel Best        = ChannelPlanes(c);
                            const VFloat8  BestSquared = VFloat8::Load(Best.Squared + At);
                            const VFloat8  BestSlant   = VFloat8::Load(Best.Slant + At);
                            const VFloat8  Tied        = CmpLt(Abs(Squared - BestSquared), Same);
                            const VFloat8  Wins        = And(InReach, Select(Tied, CmpLt(Slant, BestSlant), CmpLt(Squared, BestSquared)));
                            Select(Wins, Squared, BestSquared).Store(Best.Squared + At);
                            Select(Wins, Slant, BestSlant).Store(Best.Slant + At);
                            Select(Wins, Nearest, VFloat8::Load(Best.Nearest + At)).Store(Best.Nearest + At);
                            Min(Inside, VFloat8::Load(Best.Inside + At)).Store(Best.Inside + At);
                            Max(Outside, VFloat8::Load(Best.Outside + At)).Store(Best.Outside + At);
                        }
                    }
                }
            }

            // Marks the points of a grid that the outline fills, going up from the first row.
            TVector<uint8> Fill(int32 PerTexel) const
            {
                const int32 Columns = Width * PerTexel;
                const int32 Rows    = Height * PerTexel;
                const float Scale   = static_cast<float>(PerTexel);
                const FVector2 First = Origin + FVector2(0.5f + (PerTexel > 1 ? 0.5f / Scale : 0.0f));

                TVector<uint8> Filled;
                Filled.SetNum((Columns + 1) * Rows, 0);
                for (const FGlyphOutline::FSegment& Segment : Outline.Contours)
                {
                    const FVector2 From = (Segment.Start - First) * Scale;
                    const FVector2 To   = (Segment.End - First) * Scale;
                    const bool     bUp  = To.y > From.y;
                    const float    Per  = (To.x - From.x) / (To.y - From.y);
                    const int32    Low  = Math::Clamp(static_cast<int32>(Math::Ceil(Math::Min(From.y, To.y))), 0, Rows);
                    const int32    High = Math::Clamp(static_cast<int32>(Math::Ceil(Math::Max(From.y, To.y))), 0, Rows);
                    for (int32 Row = Low; Row < High; ++Row)
                    {
                        const float Across = From.x + (static_cast<float>(Row) - From.y) * Per;
                        const int32 Column = Math::Clamp(static_cast<int32>(Math::Ceil(Across)), 0, Columns);
                        Filled[Row * (Columns + 1) + Column] += bUp ? 0xFF : 0x01;
                    }
                }

                for (int32 Row = 0; Row < Rows; ++Row)
                {
                    uint8* Line = &Filled[Row * (Columns + 1)];
                    uint8 Winding = 0;
                    for (int32 Column = 0; Column < Columns; ++Column)
                    {
                        Winding += Line[Column];
                        Line[Column] = Winding != 0;
                    }
                }
                return Filled;
            }

            // Turns what the strokes left behind into signed distances, positive inside.
            void Resolve()
            {
                const TVector<uint8> Filled = Fill(1);
                const VFloat8 FarSquared(Reach * Reach);
                const VFloat8 Limit(HalfRange);
                for (int32 Y = 0; Y < Height; ++Y)
                {
                    for (int32 X = 0; X < Stride; X += kLanes)
                    {
                        const int32 At = Y * Stride + X;
                        LUMINA_SIMD_ALIGN32 float Signs[kLanes];
                        for (int32 i = 0; i < kLanes; ++i)
                        {
                            Signs[i] = X + i < Width && Filled[Y * (Width + 1) + X + i] != 0 ? 1.0f : -1.0f;
                        }

                        const VFloat8 Sign  = VFloat8::LoadAligned(Signs);
                        const VFloat8 True  = Min(Sqrt(VFloat8::Load(Planes[TrueSquared] + At)), Limit) * Sign;
                        VFloat8 Values[kChannels];
                        for (int32 c = 0; c < kChannels; ++c)
                        {
                            const FChannel Best    = ChannelPlanes(c);
                            const VFloat8  Nearest = VFloat8::Load(Best.Nearest + At);
                            const VFloat8  Line    = Select(CmpLt(Nearest, VFloat8::Zero()), VFloat8::Load(Best.Outside + At), VFloat8::Load(Best.Inside + At));
                            const VFloat8  Signed  = Select(CmpLt(Abs(Nearest), Abs(Line)), Nearest, Line);
                            const VFloat8  Found   = CmpLt(VFloat8::Load(Best.Squared + At), FarSquared);
                            Values[c] = Max(-Limit, Min(Limit, Select(Found, Signed, Sign * Limit)));
                        }

                        const VFloat8 Wrong = CmpLt(Median(Values[0], Values[1], Values[2]) * Sign, VFloat8::Zero());
                        for (int32 c = 0; c < kChannels; ++c)
                        {
                            Select(Wrong, True, Values[c]).Store(Planes[Value + c] + At);
                        }
                        True.Store(Planes[Alpha] + At);
                    }
                }
            }

            // Channels that swap places between two texels can cross into an edge that is not there, so such texels give theirs up.
            void FixFalseEdges()
            {
                const TVector<uint8> Filled = Fill(kChecks);
                TVector<int32> Bad;
                for (const bool bToAlpha : { false, true })
                {
                    Bad.Reset();
                    for (int32 Y = 0; Y + 1 < Height; ++Y)
                    {
                        for (int32 X = 0; X + 1 < Width; X += kLanes)
                        {
                            for (uint32 Mask = WrongCells(Filled, X, Y); Mask != 0; Mask &= Mask - 1)
                            {
                                Bad.Add(Y * Stride + X + std::countr_zero(Mask));
                            }
                        }
                    }

                    for (const int32 Cell : Bad)
                    {
                        for (const int32 At : { Cell, Cell + 1, Cell + Stride, Cell + Stride + 1 })
                        {
                            float* const Texel[kChannels] = { Planes[Value] + At, Planes[Value + 1] + At, Planes[Value + 2] + At };
                            const float Middle = Math::Max(Math::Min(*Texel[0], *Texel[1]), Math::Min(Math::Max(*Texel[0], *Texel[1]), *Texel[2]));
                            const float Flat   = bToAlpha ? Planes[Alpha][At] : Middle;
                            for (float* Out : Texel)
                            {
                                *Out = Flat;
                            }
                        }
                    }
                }
            }

            // The cells that draw a point on the wrong side where alpha alone would not, as a bit for each of eight in a row.
            uint32 WrongCells(const TVector<uint8>& Filled, int32 X, int32 Y) const
            {
                const VFloat8 Tolerance(kWrongBy);
                const int32 At = Y * Stride + X;
                const auto LowAround  = [&](const float* Plane) { return Min(Min(VFloat8::Load(Plane), VFloat8::Load(Plane + 1)), Min(VFloat8::Load(Plane + Stride), VFloat8::Load(Plane + Stride + 1))); };
                const auto HighAround = [&](const float* Plane) { return Max(Max(VFloat8::Load(Plane), VFloat8::Load(Plane + 1)), Max(VFloat8::Load(Plane + Stride), VFloat8::Load(Plane + Stride + 1))); };
                const VFloat8 Highest = Median(HighAround(Planes[Value] + At), HighAround(Planes[Value + 1] + At), HighAround(Planes[Value + 2] + At));
                if (None(And(CmpGt(Highest, Tolerance), CmpLe(LowAround(Planes[Alpha] + At), Tolerance))))
                {
                    return 0;
                }

                uint32 Wrong = 0;
                for (int32 Up = 0; Up < kChecks; ++Up)
                {
                    const VFloat8 AlongY((static_cast<float>(Up) + 0.5f) / kChecks);
                    VFloat8 Left[kChannels + 1];
                    VFloat8 Right[kChannels + 1];
                    for (int32 c = 0; c <= kChannels; ++c)
                    {
                        const float* Plane = Planes[Value + c] + At;
                        Left[c]  = Lerp(VFloat8::Load(Plane), VFloat8::Load(Plane + Stride), AlongY);
                        Right[c] = Lerp(VFloat8::Load(Plane + 1), VFloat8::Load(Plane + Stride + 1), AlongY);
                    }

                    const uint8* Line = &Filled[(Y * kChecks + Up) * (Width * kChecks + 1) + X * kChecks];
                    for (int32 Across = 0; Across < kChecks; ++Across)
                    {
                        const VFloat8 AlongX((static_cast<float>(Across) + 0.5f) / kChecks);
                        const VFloat8 Plain = Lerp(Left[kChannels], Right[kChannels], AlongX);
                        const VFloat8 Drawn = Max(Plain, Median(Lerp(Left[0], Right[0], AlongX), Lerp(Left[1], Right[1], AlongX), Lerp(Left[2], Right[2], AlongX)));
                        const uint32 Excess = static_cast<uint32>(MoveMask(And(CmpGt(Drawn, Tolerance), CmpLe(Plain, Tolerance))));
                        for (uint32 Mask = Excess; Mask != 0; Mask &= Mask - 1)
                        {
                            const int32 Lane = std::countr_zero(Mask);
                            if (X + Lane + 1 < Width && Line[Lane * kChecks + Across] == 0)
                            {
                                Wrong |= 1u << Lane;
                            }
                        }
                    }
                }
                return Wrong;
            }

            void Write(uint8* Texels) const
            {
                const VFloat8 PerTexel(255.0f / (2.0f * HalfRange));
                const VFloat8 Middle(127.5f);
                for (int32 Y = 0; Y < Height; ++Y)
                {
                    uint8* Row = Texels + (Height - 1 - Y) * Width * 4;
                    for (int32 X = 0; X < Width; X += kLanes)
                    {
                        const int32 At = Y * Stride + X;
                        VInt8 Packed = VInt8::Zero();
                        for (int32 c = kChannels; c >= 0; --c)
                        {
                            Packed = Or(ShiftLeft<8>(Packed), RoundToInt(MulAdd(VFloat8::Load(Planes[Value + c] + At), PerTexel, Middle)));
                        }

                        LUMINA_SIMD_ALIGN32 int32 Pixels[kLanes];
                        Packed.StoreAligned(Pixels);
                        Memory::Memcpy(Row + X * 4, Pixels, static_cast<size_t>(Math::Min(kLanes, Width - X)) * 4);
                    }
                }
            }

            const FGlyphOutline& Outline;
            FVector2 Origin;
            int32    Width;
            int32    Height;
            int32    Stride;
            float    HalfRange;
            // Beyond this many texels a stroke no longer has a say.
            float    Reach;

            TVector<float> Storage;
            float*         Planes[kNumPlanes];
        };
    }

    void FGlyphField::Generate(const FGlyphOutline& Outline, const FVector2& Origin, int32 InWidth, int32 InHeight, float Range)
    {
        Width  = InWidth;
        Height = InHeight;
        Texels.SetNum(Width * Height * 4);
        FFieldBuilder(Outline, Origin, Width, Height, Range).Build(Texels.GetData());
    }
}
