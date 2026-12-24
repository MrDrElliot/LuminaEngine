#include "RuntimePCH.h"
#include "GlyphOutline.h"

#include "Containers/Algorithm.h"
#include "Core/Math/SIMD/VFloat8.h"

#include <bit>
#include <cfloat>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

namespace Lumina
{
    namespace
    {
        using FSegment = FGlyphOutline::FSegment;
        using FStroke  = FGlyphOutline::FStroke;

        // How far a segment may stray from its curve, well under what one step of an 8-bit channel spans.
        constexpr float kFlatness    = 0.001f;
        constexpr int32 kMaxSteps    = 64;

        // Closer than this, two points of an outline are the same one.
        constexpr float kTouching    = 1e-3f;

        // The sine of the sharpest turn that still counts as smooth, about eight degrees.
        constexpr float kSmoothSine  = 0.141f;

        float Cross(const FVector2& A, const FVector2& B) { return A.x * B.y - A.y * B.x; }

        FVector2 DirectionOr(const FVector2& Direction, const FVector2& Fallback)
        {
            return Math::LengthSquared(Direction) > 1e-10f ? Math::Normalize(Direction) : Math::Normalize(Fallback);
        }

        bool IsCorner(const FVector2& In, const FVector2& Out)
        {
            return Math::Dot(In, Out) <= 0.0f || Math::Abs(Cross(In, Out)) > kSmoothSine;
        }

        class FContourReader
        {
        public:

            FContourReader(float InScale, TVector<FSegment>& InSegments, TVector<int32>& InLoops) : Segments(InSegments), Loops(InLoops), Scale(InScale) {}

            FT_Error Read(FT_Outline& Outline)
            {
                FT_Outline_Funcs Funcs{};
                Funcs.move_to  = [](const FT_Vector* To, void* Self) { return static_cast<FContourReader*>(Self)->MoveTo(*To); };
                Funcs.line_to  = [](const FT_Vector* To, void* Self) { return static_cast<FContourReader*>(Self)->LineTo(*To); };
                Funcs.conic_to = [](const FT_Vector* A, const FT_Vector* To, void* Self) { return static_cast<FContourReader*>(Self)->ConicTo(*A, *To); };
                Funcs.cubic_to = [](const FT_Vector* A, const FT_Vector* B, const FT_Vector* To, void* Self)
                {
                    return static_cast<FContourReader*>(Self)->CubicTo(*A, *B, *To);
                };
                const FT_Error Error = FT_Outline_Decompose(&Outline, &Funcs, this);
                EndLoop();
                return Error;
            }

        private:

            FVector2 Point(const FT_Vector& P) const { return FVector2(static_cast<float>(P.x), static_cast<float>(P.y)) * Scale; }

            void EndLoop()
            {
                if (Segments.Num() > (Loops.IsEmpty() ? 0 : Loops.Last()))
                {
                    Loops.Add(Segments.Num());
                }
            }

            int MoveTo(const FT_Vector& To)
            {
                EndLoop();
                At = Point(To);
                return 0;
            }

            int LineTo(const FT_Vector& To)
            {
                const FVector2 End = Point(To);
                return CurveTo(End - At, FVector2(0.0f), FVector2(0.0f), End);
            }

            int ConicTo(const FT_Vector& A, const FT_Vector& To)
            {
                const FVector2 Control = Point(A);
                const FVector2 End     = Point(To);
                return CurveTo((Control - At) * 2.0f, At - Control * 2.0f + End, FVector2(0.0f), End);
            }

            int CubicTo(const FT_Vector& A, const FT_Vector& B, const FT_Vector& To)
            {
                const FVector2 First  = Point(A);
                const FVector2 Second = Point(B);
                const FVector2 End    = Point(To);
                return CurveTo((First - At) * 3.0f, (At - First * 2.0f + Second) * 3.0f, End - At + (First - Second) * 3.0f, End);
            }

            // Follows At + T * (B + T * (C + T * D)) up to End.
            int CurveTo(const FVector2& B, const FVector2& C, const FVector2& D, const FVector2& End)
            {
                const float Bend  = Math::Max(Math::Length(C * 2.0f), Math::Length(C * 2.0f + D * 6.0f));
                const int32 Steps = Math::Clamp(static_cast<int32>(Math::Ceil(Math::Sqrt(Bend / (8.0f * kFlatness)))), 1, kMaxSteps);

                const FVector2 Origin = At;
                FVector2 Direction = B;
                for (int32 Step = 1; Step <= Steps; ++Step)
                {
                    const float    T    = static_cast<float>(Step) / static_cast<float>(Steps);
                    const FVector2 Next = Step == Steps ? End : Origin + (B + (C + D * T) * T) * T;
                    const FVector2 Turn = B + (C * 2.0f + D * (3.0f * T)) * T;
                    if (Next != At)
                    {
                        Segments.Add({ At, Next, DirectionOr(Direction, Next - At), DirectionOr(Turn, Next - At) });
                    }
                    At        = Next;
                    Direction = Turn;
                }
                return 0;
            }

            TVector<FSegment>& Segments;
            TVector<int32>&    Loops;
            FVector2           At = FVector2(0.0f);
            float              Scale;
        };

        // The ends of a list of segments, a register at a time. What pads the last one lies too far away to matter.
        struct FSegmentLanes
        {
            static constexpr int32 kLanes = SIMD::VFloat8::Width;

            explicit FSegmentLanes(const TVector<FSegment>& Segments)
            {
                constexpr float kNowhere = 1e15f;
                for (TVector<float>* Lane : { &StartX, &StartY, &EndX, &EndY })
                {
                    Lane->SetNum(Math::AlignUp(Segments.Num(), kLanes), kNowhere);
                }
                for (int32 i = 0; i < Segments.Num(); ++i)
                {
                    StartX[i] = Segments[i].Start.x;
                    StartY[i] = Segments[i].Start.y;
                    EndX[i]   = Segments[i].End.x;
                    EndY[i]   = Segments[i].End.y;
                }
            }

            int32 Num() const { return StartX.Num(); }

            TVector<float> StartX;
            TVector<float> StartY;
            TVector<float> EndX;
            TVector<float> EndY;
        };

        // Turns contours that may overlap into the one boundary around everything they fill.
        class FBoundaryFinder
        {
        public:

            FBoundaryFinder(const TVector<FSegment>& InContours, const TVector<int32>& InLoops) : Contours(InContours), Loops(InLoops), Lanes(InContours) {}

            // Calls Visit with each chain of segments that follow one another, and whether the last one leads back to the first.
            template <typename TVisitor>
            void ForEachChain(TVisitor&& Visit)
            {
                Prepare();
                FindMeetings();
                CutAndKeep();
                LinkPieces();

                TVector<FSegment> Chain;
                for (const bool bClosed : { false, true })
                {
                    for (int32 First = 0; First < Pieces.Num(); ++First)
                    {
                        if (Pieces[First].bVisited || (!bClosed && Pieces[First].bFollowed))
                        {
                            continue;
                        }

                        Chain.Reset();
                        int32 At = First;
                        while (At != Constants::kIndexNone && !Pieces[At].bVisited)
                        {
                            Pieces[At].bVisited = true;
                            Chain.Add(Pieces[At].Segment);
                            At = Pieces[At].Next;
                        }
                        Visit(Chain, bClosed);
                    }
                }
            }

        private:

            struct FCut
            {
                int32    Segment;
                float    Along;
                FVector2 Point;
            };

            struct FPiece
            {
                FSegment Segment;
                int32    Next      = Constants::kIndexNone;
                bool     bFollowed = false;
                bool     bVisited  = false;
                bool     bTurned   = false;
            };

            struct FBounds
            {
                FVector2 Min;
                FVector2 Max;

                bool Touches(const FBounds& Other) const
                {
                    return Min.x <= Other.Max.x + kTouching && Other.Min.x <= Max.x + kTouching && Min.y <= Other.Max.y + kTouching && Other.Min.y <= Max.y + kTouching;
                }
            };

            static constexpr int32 kLanes = FSegmentLanes::kLanes;

            void Prepare()
            {
                Blocks.SetNum(Lanes.Num() / kLanes, { FVector2(FLT_MAX), FVector2(-FLT_MAX) });
                for (int32 i = 0; i < Contours.Num(); ++i)
                {
                    const FSegment& Segment = Contours[i];
                    FBounds& Block = Blocks[i / kLanes];
                    Block.Min = Math::Min(Block.Min, Math::Min(Segment.Start, Segment.End));
                    Block.Max = Math::Max(Block.Max, Math::Max(Segment.Start, Segment.End));
                }

                After.SetNum(Contours.Num());
                Turns.SetNum(Contours.Num(), false);
                for (int32 First = 0; const int32 End : Loops)
                {
                    for (int32 i = First; i < End; ++i)
                    {
                        After[i] = i + 1 < End ? i + 1 : First;
                    }
                    // Where a loop begins nothing is known about it yet.
                    Turns[First] = true;
                    First = End;
                }
            }

            void FindMeetings()
            {
                for (int32 First = 0; First < Blocks.Num(); ++First)
                {
                    for (int32 Second = First; Second < Blocks.Num(); ++Second)
                    {
                        if (Blocks[First].Touches(Blocks[Second]))
                        {
                            FindMeetingsBetween(First * kLanes, Second * kLanes);
                        }
                    }
                }
            }

            void FindMeetingsBetween(int32 FirstBlock, int32 SecondBlock)
            {
                using namespace SIMD;
                const VFloat8 AX    = VFloat8::Load(&Lanes.StartX[SecondBlock]);
                const VFloat8 AY    = VFloat8::Load(&Lanes.StartY[SecondBlock]);
                const VFloat8 BX    = VFloat8::Load(&Lanes.EndX[SecondBlock]);
                const VFloat8 BY    = VFloat8::Load(&Lanes.EndY[SecondBlock]);
                const VFloat8 Slack(kTouching);
                const VFloat8 LowX  = Min(AX, BX) - Slack;
                const VFloat8 LowY  = Min(AY, BY) - Slack;
                const VFloat8 HighX = Max(AX, BX) + Slack;
                const VFloat8 HighY = Max(AY, BY) + Slack;
                for (int32 i = FirstBlock; i < Math::Min(FirstBlock + kLanes, Contours.Num()); ++i)
                {
                    const VFloat8 FromX(Contours[i].Start.x);
                    const VFloat8 FromY(Contours[i].Start.y);
                    const VFloat8 ToX(Contours[i].End.x);
                    const VFloat8 ToY(Contours[i].End.y);
                    const VFloat8 InX = And(CmpLe(LowX, Max(FromX, ToX)), CmpGe(HighX, Min(FromX, ToX)));
                    const VFloat8 InY = And(CmpLe(LowY, Max(FromY, ToY)), CmpGe(HighY, Min(FromY, ToY)));
                    for (uint32 Mask = static_cast<uint32>(MoveMask(And(InX, InY))); Mask != 0; Mask &= Mask - 1)
                    {
                        const int32 Other = SecondBlock + std::countr_zero(Mask);
                        if (Other > i)
                        {
                            Meet(i, Other);
                        }
                    }
                }
            }

            void Meet(int32 First, int32 Second)
            {
                const FSegment& A = Contours[First];
                const FSegment& B = Contours[Second];
                if (After[First] == Second || After[Second] == First)
                {
                    // Neighbors share an end, so they only meet elsewhere where one turns right back over the other.
                    const FSegment& In  = After[First] == Second ? A : B;
                    const FSegment& Out = After[First] == Second ? B : A;
                    const int32 InIndex = After[First] == Second ? First : Second;
                    CutAt(InIndex, Out.End, After[After[InIndex]]);
                    CutAt(After[InIndex], In.Start, InIndex);
                    return;
                }

                const bool bTouches = MeetsAt(First, Second, B.Start) | MeetsAt(First, After[Second], B.End) | CutAt(Second, A.Start, First) | CutAt(Second, A.End, After[First]);
                if (bTouches)
                {
                    return;
                }

                const FVector2 AlongA = A.End - A.Start;
                const FVector2 AlongB = B.End - B.Start;
                const float FromStart = Cross(AlongB, A.Start - B.Start);
                const float FromEnd   = Cross(AlongB, A.End - B.Start);
                if ((FromStart < 0.0f) != (FromEnd < 0.0f) && (Cross(AlongA, B.Start - A.Start) < 0.0f) != (Cross(AlongA, B.End - A.Start) < 0.0f))
                {
                    const FVector2 Point = A.Start + AlongA * (FromStart / (FromStart - FromEnd));
                    Cuts.Add({ First, Math::Length(Point - A.Start), Point });
                    Cuts.Add({ Second, Math::Length(Point - B.Start), Point });
                }
            }

            static bool IsSame(const FVector2& A, const FVector2& B) { return Math::LengthSquared(A - B) <= kTouching * kTouching; }

            // Whether a segment touches the point another one starts from, cutting it where that lies between its ends.
            bool MeetsAt(int32 Segment, int32 Starting, const FVector2& Point)
            {
                if (CutAt(Segment, Point, Starting))
                {
                    return true;
                }

                const bool bAtStart = IsSame(Contours[Segment].Start, Point);
                if (!bAtStart && !IsSame(Contours[Segment].End, Point))
                {
                    return false;
                }
                Turns[bAtStart ? Segment : After[Segment]] = true;
                Turns[Starting] = true;
                return true;
            }

            bool CutAt(int32 Segment, const FVector2& Point, int32 Starting)
            {
                const FSegment& Cut = Contours[Segment];
                const FVector2 Along  = Cut.End - Cut.Start;
                const float    Length = Math::Length(Along);
                const float    At     = Math::Dot(Point - Cut.Start, Along) / Length;
                if (At <= kTouching || At >= Length - kTouching || Math::Abs(Cross(Along, Point - Cut.Start)) > kTouching * Length)
                {
                    return false;
                }
                Cuts.Add({ Segment, At, Point });
                Turns[Starting] = true;
                return true;
            }

            void CutAndKeep()
            {
                Algo::Sort(Cuts, [](const FCut& A, const FCut& B) { return A.Segment != B.Segment ? A.Segment < B.Segment : A.Along < B.Along; });

                TVector<FSegment> Run;
                for (int32 NextCut = 0, First = 0; const int32 End : Loops)
                {
                    const int32 FirstPiece = Pieces.Num();
                    for (int32 i = First; i < End; ++i)
                    {
                        if (Turns[i])
                        {
                            KeepRun(Run);
                        }

                        FSegment Rest = Contours[i];
                        const float Length = Math::Length(Rest.End - Rest.Start);
                        for (; NextCut < Cuts.Num() && Cuts[NextCut].Segment == i; ++NextCut)
                        {
                            const FCut& Cut = Cuts[NextCut];
                            if (Cut.Point == Rest.Start)
                            {
                                continue;
                            }
                            const FVector2 Direction = DirectionOr(Math::Lerp(Contours[i].StartDirection, Contours[i].EndDirection, Cut.Along / Length), Rest.End - Rest.Start);
                            Run.Add({ Rest.Start, Cut.Point, Rest.StartDirection, Direction });
                            KeepRun(Run);
                            Rest.Start          = Cut.Point;
                            Rest.StartDirection = Direction;
                        }
                        if (Rest.Start != Rest.End)
                        {
                            Run.Add(Rest);
                        }
                    }
                    KeepRun(Run);

                    // Pieces that were turned around come out last to first, so that they too are found in the order they run.
                    if (Pieces.Num() > FirstPiece && Pieces.Last().bTurned)
                    {
                        Algo::Reverse(Pieces.begin() + FirstPiece, Pieces.end());
                    }
                    First = End;
                }
            }

            // Keeps segments that follow one another if they separate the inside from the outside, with the inside to their left.
            void KeepRun(TVector<FSegment>& Run)
            {
                if (Run.IsEmpty())
                {
                    return;
                }

                // All of them have the same on either side, and the longest one has the most room to tell.
                const FSegment* Longest = &Run[0];
                for (const FSegment& Segment : Run)
                {
                    if (Math::LengthSquared(Segment.End - Segment.Start) > Math::LengthSquared(Longest->End - Longest->Start))
                    {
                        Longest = &Segment;
                    }
                }

                const FVector2 Along  = Longest->End - Longest->Start;
                const FVector2 Middle = (Longest->Start + Longest->End) * 0.5f;
                const FVector2 Left   = FVector2(-Along.y, Along.x) * Math::Min(0.25f, kTouching / Math::Length(Along));
                const bool bTurned = IsFilled(Middle - Left);
                if (IsFilled(Middle + Left) != bTurned)
                {
                    const int32 First = Pieces.Num();
                    for (const FSegment& Segment : Run)
                    {
                        Pieces.Add({ bTurned ? FSegment{ Segment.End, Segment.Start, -Segment.EndDirection, -Segment.StartDirection } : Segment });
                        Pieces.Last().bTurned = bTurned;
                    }

                    // Contours that share an edge meet at both its ends, which leaves it a run of its own in each of them.
                    const auto IsKept = [&](const FPiece& Piece) { return IsSame(Piece.Segment.Start, Pieces[First].Segment.Start) && IsSame(Piece.Segment.End, Pieces[First].Segment.End); };
                    if (Run.Num() == 1 && Algo::FindIf(Pieces.begin(), Pieces.begin() + First, IsKept) != Pieces.begin() + First)
                    {
                        Pieces.RemoveAt(First);
                    }
                }
                Run.Reset();
            }

            bool IsFilled(const FVector2& Point) const
            {
                using namespace SIMD;
                const VFloat8 X(Point.x);
                const VFloat8 Y(Point.y);
                int32 Winding = 0;
                for (int32 Block = 0; Block < Contours.Num(); Block += kLanes)
                {
                    const VFloat8 AX = VFloat8::Load(&Lanes.StartX[Block]);
                    const VFloat8 AY = VFloat8::Load(&Lanes.StartY[Block]);
                    const VFloat8 BX = VFloat8::Load(&Lanes.EndX[Block]);
                    const VFloat8 BY = VFloat8::Load(&Lanes.EndY[Block]);
                    const VFloat8 FromBelow = CmpLe(AY, Y);
                    const VFloat8 ToBelow   = CmpLe(BY, Y);
                    const VFloat8 Side      = (BX - AX) * (Y - AY) - (BY - AY) * (X - AX);
                    const VFloat8 Up        = And(AndNot(ToBelow, FromBelow), CmpGt(Side, VFloat8::Zero()));
                    const VFloat8 Down      = And(AndNot(FromBelow, ToBelow), CmpLt(Side, VFloat8::Zero()));
                    Winding += std::popcount(static_cast<uint32>(MoveMask(Up))) - std::popcount(static_cast<uint32>(MoveMask(Down)));
                }
                return Winding != 0;
            }

            // Pieces are in the order their loop ran, so most lead straight to the one after them.
            void LinkPieces()
            {
                int32 First = 0;
                for (int32 i = 0; i < Pieces.Num(); ++i)
                {
                    const int32 Next = i + 1 < Pieces.Num() && Pieces[i + 1].Segment.Start == Pieces[i].Segment.End ? i + 1 : First;
                    if (Pieces[Next].Segment.Start == Pieces[i].Segment.End && !Pieces[Next].bFollowed)
                    {
                        Link(i, Next);
                    }
                    First = Next == i + 1 ? First : i + 1;
                }

                for (int32 i = 0; i < Pieces.Num(); ++i)
                {
                    if (Pieces[i].Next != Constants::kIndexNone)
                    {
                        continue;
                    }
                    const auto Next = Algo::FindIf(Pieces, [&](const FPiece& Piece) { return !Piece.bFollowed && IsSame(Piece.Segment.Start, Pieces[i].Segment.End); });
                    if (Next != Pieces.end())
                    {
                        Link(i, static_cast<int32>(Next - Pieces.begin()));
                    }
                }
            }

            void Link(int32 From, int32 To)
            {
                Pieces[From].Next    = To;
                Pieces[To].bFollowed = true;
            }

            const TVector<FSegment>& Contours;
            const TVector<int32>&    Loops;

            FSegmentLanes            Lanes;
            // What each register of them reaches.
            TVector<FBounds>         Blocks;

            // The segment each one leads to, and whether the filled side may change where it starts.
            TVector<int32>   After;
            TVector<bool>    Turns;
            TVector<FCut>    Cuts;
            TVector<FPiece>  Pieces;
        };

        // Cuts the boundary into strokes, and gives them channels so that the two at any corner share exactly one.
        class FStrokeMaker
        {
        public:

            explicit FStrokeMaker(FGlyphOutline& InOutline) : Outline(InOutline) {}

            void Add(const TVector<FSegment>& Chain, bool bClosed)
            {
                Corners.Reset();
                for (int32 i = 0; i < Chain.Num(); ++i)
                {
                    const bool bOpenEnd = i == 0 && !bClosed;
                    if (bOpenEnd || IsCorner(Chain[i == 0 ? Chain.Num() - 1 : i - 1].EndDirection, Chain[i].StartDirection))
                    {
                        Corners.Add(i);
                    }
                }

                const int32 First = Outline.Boundary.Num();
                const int32 Turn  = Corners.IsEmpty() ? 0 : Corners[0];
                Outline.Boundary.Append(Chain.GetData() + Turn, Chain.Num() - Turn);
                Outline.Boundary.Append(Chain.GetData(), Turn);

                const int32 FirstStroke = Outline.Strokes.Num();
                if (Corners.IsEmpty() || Chain.Num() < 3)
                {
                    AddStroke(First, Chain.Num(), !Corners.IsEmpty() || !bClosed);
                }
                else if (Corners.Num() == 1)
                {
                    // The corner needs different channels on its two sides, so they change over somewhere smooth.
                    const int32 Third = Chain.Num() / 3;
                    AddStroke(First, Third, true);
                    AddStroke(First + Third, Chain.Num() - 2 * Third, true);
                    AddStroke(First + Chain.Num() - Third, Third, true);
                    Outline.Strokes[FirstStroke + 1].Channels = FGlyphOutline::kAllChannels;
                }
                else
                {
                    for (int32 i = 0; i < Corners.Num(); ++i)
                    {
                        const int32 End = i + 1 < Corners.Num() ? Corners[i + 1] : Chain.Num() + Turn;
                        AddStroke(First + Corners[i] - Turn, End - Corners[i], true);
                    }
                }
                Chains.Add({ FirstStroke, Outline.Strokes.Num() - FirstStroke, bClosed });
                FindBisectors(FirstStroke, bClosed);
            }

            void PickChannels()
            {
                FindFacing();
                for (const FChain& Chain : Chains)
                {
                    // Only the last one picked can be left without a choice, which matters least where it faces nothing.
                    int32 Least = 0;
                    for (int32 i = 1; i < Chain.Num; ++i)
                    {
                        Least = Crowding[Chain.First + i] < Crowding[Chain.First + Least] ? i : Least;
                    }
                    for (int32 i = 1; i <= Chain.Num; ++i)
                    {
                        PickFor(Chain, Chain.First + (Least + i) % Chain.Num);
                    }
                }
            }

        private:

            struct FChain
            {
                int32 First;
                int32 Num;
                bool  bClosed;
            };

            // Another stroke across the ink from one, so near that the texels between blur the two unless their channels differ.
            struct FFacing
            {
                int32 Stroke;
                int32 Other;
                float Closeness;
            };

            static constexpr uint8 kPairs[3] = { 0b110, 0b101, 0b011 };

            // Ink thinner than this many texels has its two sides told apart.
            static constexpr float kThin     = 2.5f;
            static constexpr int32 kLooks    = 4;

            void AddStroke(int32 First, int32 Num, bool bHasEnds)
            {
                FStroke& Stroke = Outline.Strokes.AddDefaultedGetRef();
                Stroke.First    = First;
                Stroke.Num      = Num;
                Stroke.bHasEnds = bHasEnds;
                Stroke.StartBisector = Outline.Boundary[First].StartDirection;
                Stroke.EndBisector   = Outline.Boundary[First + Num - 1].EndDirection;
            }

            void FindBisectors(int32 First, bool bClosed)
            {
                TVector<FStroke>& Strokes = Outline.Strokes;
                for (int32 i = bClosed ? First : First + 1; i < Strokes.Num(); ++i)
                {
                    FStroke& Before = Strokes[i == First ? Strokes.Num() - 1 : i - 1];
                    const FVector2 In  = Outline.Boundary[Before.First + Before.Num - 1].EndDirection;
                    const FVector2 Out = Outline.Boundary[Strokes[i].First].StartDirection;
                    const FVector2 Bisector = DirectionOr(In + Out, FVector2(-In.y, In.x));
                    Before.EndBisector       = Bisector;
                    Strokes[i].StartBisector = Bisector;
                }
            }

            void FindFacing()
            {
                const FSegmentLanes Lanes(Outline.Boundary);
                StrokeOf.SetNum(Outline.Boundary.Num());
                for (int32 i = 0; i < Outline.Strokes.Num(); ++i)
                {
                    const FStroke& Stroke = Outline.Strokes[i];
                    Algo::Fill(StrokeOf.begin() + Stroke.First, StrokeOf.begin() + Stroke.First + Stroke.Num, i);
                }

                for (int32 i = 0; i < Outline.Strokes.Num(); ++i)
                {
                    const FStroke& Stroke = Outline.Strokes[i];
                    for (int32 Look = 0; Look < kLooks; ++Look)
                    {
                        const float     Along   = (static_cast<float>(Look) + 0.5f) / kLooks * static_cast<float>(Stroke.Num);
                        const FSegment& Segment = Outline.Boundary[Stroke.First + static_cast<int32>(Along)];
                        LookAcross(Lanes, i, Math::Lerp(Segment.Start, Segment.End, Along - Math::Floor(Along)), Segment.End - Segment.Start);
                    }
                }

                Algo::Sort(Facing, [](const FFacing& A, const FFacing& B) { return A.Stroke < B.Stroke; });
                Crowding.SetNum(Outline.Strokes.Num(), 0.0f);
                for (const FFacing& Pair : Facing)
                {
                    Crowding[Pair.Stroke] += Pair.Closeness;
                }
            }

            void LookAcross(const FSegmentLanes& Lanes, int32 Stroke, const FVector2& From, const FVector2& Direction)
            {
                using namespace SIMD;
                const VFloat8 X(From.x);
                const VFloat8 Y(From.y);
                int32 Seen     = Constants::kIndexNone;
                float Distance = kThin;
                const auto AddSeen = [&]
                {
                    if (Seen != Constants::kIndexNone)
                    {
                        Facing.Add({ Stroke, Seen, kThin - Distance });
                        Facing.Add({ Seen, Stroke, kThin - Distance });
                    }
                };

                for (int32 Block = 0; Block < Lanes.Num(); Block += FSegmentLanes::kLanes)
                {
                    const VFloat8 AX     = VFloat8::Load(&Lanes.StartX[Block]);
                    const VFloat8 AY     = VFloat8::Load(&Lanes.StartY[Block]);
                    const VFloat8 AlongX = VFloat8::Load(&Lanes.EndX[Block]) - AX;
                    const VFloat8 AlongY = VFloat8::Load(&Lanes.EndY[Block]) - AY;
                    const VFloat8 T      = Max(VFloat8::Zero(), Min(VFloat8(1.0f), ((X - AX) * AlongX + (Y - AY) * AlongY) / (AlongX * AlongX + AlongY * AlongY)));
                    const VFloat8 ToX    = AX + AlongX * T - X;
                    const VFloat8 ToY    = AY + AlongY * T - Y;
                    const VFloat8 Far    = Sqrt(ToX * ToX + ToY * ToY);
                    const VFloat8 IsLeft = CmpGt(VFloat8(Direction.x) * ToY - VFloat8(Direction.y) * ToX, VFloat8::Zero());
                    for (uint32 Mask = static_cast<uint32>(MoveMask(And(IsLeft, CmpLt(Far, VFloat8(kThin))))); Mask != 0; Mask &= Mask - 1)
                    {
                        const int32 Lane  = std::countr_zero(Mask);
                        const int32 Other = StrokeOf[Block + Lane];
                        if (Other == Stroke)
                        {
                            continue;
                        }
                        if (Other != Seen)
                        {
                            AddSeen();
                            Seen     = Other;
                            Distance = kThin;
                        }
                        Distance = Math::Min(Distance, Far[Lane]);
                    }
                }
                AddSeen();
            }

            void PickFor(const FChain& Chain, int32 Index)
            {
                FStroke& Stroke = Outline.Strokes[Index];
                if (Stroke.Channels != 0)
                {
                    return;
                }

                float Costs[3] = {};
                const auto AddCost = [&](int32 Other, float Cost)
                {
                    for (int32 i = 0; i < 3; ++i)
                    {
                        Costs[i] += Outline.Strokes[Other].Channels == kPairs[i] ? Cost : 0.0f;
                    }
                };

                const int32 Last = Chain.First + Chain.Num - 1;
                if (Chain.bClosed || Index != Chain.First)
                {
                    AddCost(Index == Chain.First ? Last : Index - 1, FLT_MAX * 0.25f);
                }
                if (Chain.bClosed || Index != Last)
                {
                    AddCost(Index == Last ? Chain.First : Index + 1, FLT_MAX * 0.25f);
                }
                const FFacing* Pair = Algo::LowerBound(Facing.begin(), Facing.end(), Index, [](const FFacing& A, int32 B) { return A.Stroke < B; });
                for (; Pair != Facing.end() && Pair->Stroke == Index; ++Pair)
                {
                    AddCost(Pair->Other, Pair->Closeness);
                }

                int32 Best = Index % 3;
                for (const int32 Other : { (Index + 1) % 3, (Index + 2) % 3 })
                {
                    Best = Costs[Other] < Costs[Best] ? Other : Best;
                }
                Stroke.Channels = kPairs[Best];
            }

            FGlyphOutline&   Outline;
            TVector<int32>   Corners;
            TVector<FChain>  Chains;
            TVector<int32>   StrokeOf;
            TVector<FFacing> Facing;
            // How much of the ink around each stroke is thin.
            TVector<float>   Crowding;
        };
    }

    bool FGlyphOutline::Read(FT_FaceRec_* Face, uint32 GlyphIndex, float TexelsPerEm)
    {
        Contours.Reset();
        Loops.Reset();
        if (!FT_IS_SCALABLE(Face) || Face->units_per_EM == 0 || FT_Load_Glyph(Face, GlyphIndex, FT_LOAD_NO_SCALE) != 0 || Face->glyph->format != FT_GLYPH_FORMAT_OUTLINE)
        {
            return false;
        }

        const float UnitsPerEm = static_cast<float>(Face->units_per_EM);
        Advance = static_cast<float>(Face->glyph->metrics.horiAdvance) / UnitsPerEm;
        if (FContourReader(TexelsPerEm / UnitsPerEm, Contours, Loops).Read(Face->glyph->outline) != 0)
        {
            return false;
        }

        Min = FVector2(Contours.IsEmpty() ? 0.0f : FLT_MAX);
        Max = -Min;
        for (const FSegment& Segment : Contours)
        {
            Min = Math::Min(Min, Segment.Start);
            Max = Math::Max(Max, Segment.Start);
        }
        return true;
    }

    void FGlyphOutline::FindBoundary()
    {
        Boundary.Reset();
        Strokes.Reset();
        FStrokeMaker Maker(*this);
        FBoundaryFinder(Contours, Loops).ForEachChain([&](const TVector<FSegment>& Chain, bool bClosed) { Maker.Add(Chain, bClosed); });
        Maker.PickChannels();
    }
}
