#include "UIDrawing.h"

#include "Containers/Algorithm.h"

#include <charconv>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_STROKER_H

namespace Lumina
{
    namespace
    {
        constexpr int32 kDeepestShape = 24;
        constexpr int32 kRampSteps = 256;
        constexpr int32 kCurvePieces = 16;
        constexpr int32 kMostCurvePieces = 128;
        // Farther out than any picture reaches, and near enough for the rasterizer to count with.
        constexpr float kFarthestPixel = 16000.0f;

        NODISCARD bool IsName(FStringView Text, FStringView Name) { return EqualsIgnoreCase(Text, Name); }

        // Brings x and y to A x + C y + E and B x + D y + F.
        struct FAffine
        {
            float A = 1.0f, B = 0.0f, C = 0.0f, D = 1.0f, E = 0.0f, F = 0.0f;

            NODISCARD FVector2 Apply(FVector2 P) const { return FVector2(A * P.x + C * P.y + E, B * P.x + D * P.y + F); }
            NODISCARD float Determinant() const { return A * D - B * C; }

            // What Inner does comes first.
            NODISCARD FAffine operator*(const FAffine& Inner) const
            {
                return { A * Inner.A + C * Inner.B, B * Inner.A + D * Inner.B, A * Inner.C + C * Inner.D, B * Inner.C + D * Inner.D,
                    A * Inner.E + C * Inner.F + E, B * Inner.E + D * Inner.F + F };
            }

            NODISCARD FAffine Inverse() const
            {
                const float Whole = Determinant();
                const float Scale = Whole != 0.0f ? 1.0f / Whole : 0.0f;
                return { D * Scale, -B * Scale, -C * Scale, A * Scale, (C * F - D * E) * Scale, (B * E - A * F) * Scale };
            }
        };

        // Reads the lists of numbers that paths, points and transforms are written as.
        struct FNumbers
        {
            FStringView Text;
            int32       At = 0;

            void SkipBlanks()
            {
                while (At < Text.Len() && FStringView(" \t\r\n\f,").Contains(Text[At]))
                {
                    ++At;
                }
            }

            bool Next(float& Out)
            {
                SkipBlanks();
                At += At < Text.Len() && Text[At] == '+' ? 1 : 0;
                const auto [End, Error] = std::from_chars(Text.GetData() + At, Text.GetData() + Text.Len(), Out);
                if (Error != std::errc())
                {
                    return false;
                }
                At = int32(End - Text.GetData());
                return true;
            }

            bool Next(FVector2& Out) { return Next(Out.x) && Next(Out.y); }

            // The two flags of an arc may stand right against each other.
            bool NextFlag(bool& Out)
            {
                SkipBlanks();
                if (At >= Text.Len() || (Text[At] != '0' && Text[At] != '1'))
                {
                    return false;
                }
                Out = Text[At++] == '1';
                return true;
            }
        };

        FVector2 ConicAt(FVector2 A, FVector2 B, FVector2 C, float T)
        {
            const float U = 1.0f - T;
            return A * (U * U) + B * (2.0f * U * T) + C * (T * T);
        }

        FVector2 CubicAt(FVector2 A, FVector2 B, FVector2 C, FVector2 D, float T)
        {
            const float U = 1.0f - T;
            return A * (U * U * U) + B * (3.0f * U * U * T) + C * (3.0f * U * T * T) + D * (T * T * T);
        }

        enum class EStep : uint8 { Move, Line, Conic, Cubic, Close };

        struct FStep
        {
            EStep    Kind = EStep::Move;
            // The control points and then the end.
            FVector2 Points[3];
        };

        NODISCARD constexpr int32 NumPoints(EStep Kind) { return Kind == EStep::Close ? 0 : Kind == EStep::Conic ? 2 : Kind == EStep::Cubic ? 3 : 1; }

        struct FShape
        {
            TVector<FStep> Steps;
            FVector2       Pen{ 0.0f, 0.0f };
            FVector2       Start{ 0.0f, 0.0f };
            bool           bOpen = false;

            void Move(FVector2 To)
            {
                Pen = Start = To;
                bOpen = false;
            }

            void Add(EStep Kind, FVector2 A, FVector2 B = {}, FVector2 C = {})
            {
                if (!bOpen)
                {
                    Steps.Add({ EStep::Move, { Pen } });
                    Start = Pen;
                    bOpen = true;
                }
                Steps.Add({ Kind, { A, B, C } });
                Pen = Kind == EStep::Cubic ? C : Kind == EStep::Conic ? B : A;
            }

            void Line(FVector2 To) { Add(EStep::Line, To); }

            void Close()
            {
                if (bOpen)
                {
                    Steps.Add({ EStep::Close });
                }
                Pen = Start;
                bOpen = false;
            }

            void Arc(FVector2 Radius, float Turn, bool bLarge, bool bSweep, FVector2 To);
            void Ellipse(FVector2 Center, FVector2 Radius);
            void Rect(FVector2 Corner, FVector2 Extent, FVector2 Radius);
            void Read(FStringView Path);
            void ReadPoints(FStringView Points, bool bClosed);

            // Calls Function(From, To, bFirst) for the pieces of straight line that come close to the shape.
            template<typename F>
            void ForEachPiece(F&& Function) const
            {
                FVector2 First(0.0f, 0.0f);
                FVector2 From(0.0f, 0.0f);
                bool bFirst = false;
                const auto Go = [&](FVector2 To) { Function(From, To, bFirst); From = To; bFirst = false; };
                for (const FStep& Step : Steps)
                {
                    const FVector2 Begin = From;
                    const FVector2* P = Step.Points;
                    switch (Step.Kind)
                    {
                    case EStep::Move:  First = From = P[0]; bFirst = true; break;
                    case EStep::Line:  Go(P[0]); break;
                    case EStep::Close: Go(First); break;
                    default:
                        for (int32 Piece = 1; Piece <= kCurvePieces; ++Piece)
                        {
                            const float T = float(Piece) / float(kCurvePieces);
                            Go(Step.Kind == EStep::Conic ? ConicAt(Begin, P[0], P[1], T) : CubicAt(Begin, P[0], P[1], P[2], T));
                        }
                    }
                }
            }

            // Left, top, width and height.
            NODISCARD FVector4 Bounds() const
            {
                FVector2 Least(FLT_MAX, FLT_MAX);
                FVector2 Most(-FLT_MAX, -FLT_MAX);
                ForEachPiece([&](FVector2 From, FVector2 To, bool)
                {
                    Least = Math::Min(Least, Math::Min(From, To));
                    Most = Math::Max(Most, Math::Max(From, To));
                });
                return Most.x < Least.x ? FVector4(0.0f, 0.0f, 0.0f, 0.0f) : FVector4(Least.x, Least.y, Most.x - Least.x, Most.y - Least.y);
            }
        };

        // Follows the note on elliptical arcs in the SVG specification, from the two ends to the center between them.
        void FShape::Arc(FVector2 Radius, float Turn, bool bLarge, bool bSweep, FVector2 To)
        {
            const FVector2 From = Pen;
            Radius = FVector2(Math::Abs(Radius.x), Math::Abs(Radius.y));
            if (Radius.x == 0.0f || Radius.y == 0.0f || From == To)
            {
                Line(To);
                return;
            }
            const float Cos = Math::Cos(Turn);
            const float Sin = Math::Sin(Turn);
            const FVector2 Half = (From - To) * 0.5f;
            const FVector2 Flat(Cos * Half.x + Sin * Half.y, -Sin * Half.x + Cos * Half.y);
            const float Reach = Math::Sqrt(Flat.x * Flat.x / (Radius.x * Radius.x) + Flat.y * Flat.y / (Radius.y * Radius.y));
            Radius = Radius * Math::Max(Reach, 1.0f);
            const float XX = Radius.x * Radius.x;
            const float YY = Radius.y * Radius.y;
            const float Below = XX * Flat.y * Flat.y + YY * Flat.x * Flat.x;
            const float Off = (bLarge == bSweep ? -1.0f : 1.0f) * Math::Sqrt(Math::Max(XX * YY - Below, 0.0f) / Below);
            const FVector2 Middle(Off * Radius.x * Flat.y / Radius.y, -Off * Radius.y * Flat.x / Radius.x);
            const FVector2 Center = FVector2(Cos * Middle.x - Sin * Middle.y, Sin * Middle.x + Cos * Middle.y) + (From + To) * 0.5f;
            const float Begin = Math::Atan2((Flat.y - Middle.y) / Radius.y, (Flat.x - Middle.x) / Radius.x);
            float Sweep = Math::Atan2((-Flat.y - Middle.y) / Radius.y, (-Flat.x - Middle.x) / Radius.x) - Begin;
            constexpr float kTurn = Math::TwoPi<float>();
            Sweep += bSweep && Sweep < 0.0f ? kTurn : !bSweep && Sweep > 0.0f ? -kTurn : 0.0f;

            const int32 Pieces = Math::Max(int32(Math::Ceil(Math::Abs(Sweep) / (kTurn * 0.25f) - 0.001f)), 1);
            const float Step = Sweep / float(Pieces);
            const float Pull = 4.0f / 3.0f * Math::Tan(Step * 0.25f);
            const auto Place = [&](FVector2 P) { P = P * Radius; return Center + FVector2(Cos * P.x - Sin * P.y, Sin * P.x + Cos * P.y); };
            for (int32 Piece = 0; Piece < Pieces; ++Piece)
            {
                const float A = Begin + Step * float(Piece);
                const float B = A + Step;
                const FVector2 First(Math::Cos(A), Math::Sin(A));
                const FVector2 Last(Math::Cos(B), Math::Sin(B));
                Add(EStep::Cubic, Place(First + FVector2(-First.y, First.x) * Pull), Place(Last - FVector2(-Last.y, Last.x) * Pull), Piece + 1 == Pieces ? To : Place(Last));
            }
        }

        void FShape::Ellipse(FVector2 Center, FVector2 Radius)
        {
            if (Radius.x > 0.0f && Radius.y > 0.0f)
            {
                Move(Center + FVector2(Radius.x, 0.0f));
                Arc(Radius, 0.0f, false, true, Center - FVector2(Radius.x, 0.0f));
                Arc(Radius, 0.0f, false, true, Center + FVector2(Radius.x, 0.0f));
                Close();
            }
        }

        void FShape::Rect(FVector2 Corner, FVector2 Extent, FVector2 Radius)
        {
            if (Extent.x <= 0.0f || Extent.y <= 0.0f)
            {
                return;
            }
            Radius = Math::Min(Radius, Extent * 0.5f);
            const FVector2 End = Corner + Extent;
            const bool bRound = Radius.x > 0.0f && Radius.y > 0.0f;
            const auto Turn = [&](FVector2 To)
            {
                if (bRound)
                {
                    Arc(Radius, 0.0f, false, true, To);
                }
            };
            Radius = bRound ? Radius : FVector2(0.0f, 0.0f);
            Move(FVector2(Corner.x + Radius.x, Corner.y));
            Line(FVector2(End.x - Radius.x, Corner.y));
            Turn(FVector2(End.x, Corner.y + Radius.y));
            Line(FVector2(End.x, End.y - Radius.y));
            Turn(FVector2(End.x - Radius.x, End.y));
            Line(FVector2(Corner.x + Radius.x, End.y));
            Turn(FVector2(Corner.x, End.y - Radius.y));
            Line(FVector2(Corner.x, Corner.y + Radius.y));
            Turn(FVector2(Corner.x + Radius.x, Corner.y));
            Close();
        }

        // Stops at the first thing that makes no sense and keeps everything before it.
        void FShape::Read(FStringView Path)
        {
            FNumbers In{ Path };
            FVector2 Control(0.0f, 0.0f);
            char Command = 0;
            char Previous = 0;
            for (;;)
            {
                In.SkipBlanks();
                if (In.At >= Path.Len())
                {
                    return;
                }
                const char Next = Path[In.At];
                if ((Next >= 'a' && Next <= 'z') || (Next >= 'A' && Next <= 'Z'))
                {
                    Command = Next;
                    ++In.At;
                }
                const bool bRelative = Command >= 'a';
                const FVector2 Base = bRelative ? Pen : FVector2(0.0f, 0.0f);
                const char Kind = char(Command & ~0x20);
                FVector2 P[3];
                switch (Kind)
                {
                case 'M':
                    if (!In.Next(P[0])) { return; }
                    Move(Base + P[0]);
                    // More points after the first are lines.
                    Command = bRelative ? 'l' : 'L';
                    break;
                case 'Z':
                    Close();
                    Command = 0;
                    break;
                case 'L':
                    if (!In.Next(P[0])) { return; }
                    Line(Base + P[0]);
                    break;
                case 'H':
                    if (!In.Next(P[0].x)) { return; }
                    Line(FVector2(Base.x + P[0].x, Pen.y));
                    break;
                case 'V':
                    if (!In.Next(P[0].y)) { return; }
                    Line(FVector2(Pen.x, Base.y + P[0].y));
                    break;
                case 'C':
                    if (!In.Next(P[0]) || !In.Next(P[1]) || !In.Next(P[2])) { return; }
                    Control = Base + P[1];
                    Add(EStep::Cubic, Base + P[0], Control, Base + P[2]);
                    break;
                case 'S':
                {
                    if (!In.Next(P[1]) || !In.Next(P[2])) { return; }
                    const FVector2 First = Previous == 'C' || Previous == 'S' ? Pen * 2.0f - Control : Pen;
                    Control = Base + P[1];
                    Add(EStep::Cubic, First, Control, Base + P[2]);
                    break;
                }
                case 'Q':
                    if (!In.Next(P[0]) || !In.Next(P[1])) { return; }
                    Control = Base + P[0];
                    Add(EStep::Conic, Control, Base + P[1]);
                    break;
                case 'T':
                    if (!In.Next(P[0])) { return; }
                    Control = Previous == 'Q' || Previous == 'T' ? Pen * 2.0f - Control : Pen;
                    Add(EStep::Conic, Control, Base + P[0]);
                    break;
                case 'A':
                {
                    float Turn = 0.0f;
                    bool bLarge = false;
                    bool bSweep = false;
                    if (!In.Next(P[0]) || !In.Next(Turn) || !In.NextFlag(bLarge) || !In.NextFlag(bSweep) || !In.Next(P[1])) { return; }
                    Arc(P[0], Math::Radians(Turn), bLarge, bSweep, Base + P[1]);
                    break;
                }
                default:
                    return;
                }
                Previous = Kind;
            }
        }

        void FShape::ReadPoints(FStringView Points, bool bClosed)
        {
            FNumbers In{ Points };
            FVector2 Point;
            for (bool bFirst = true; In.Next(Point); bFirst = false)
            {
                bFirst ? Move(Point) : Line(Point);
            }
            if (bClosed)
            {
                Close();
            }
        }

        // The same shape as dashes, each a line of its own.
        FShape MakeDashes(const FShape& Shape, const TVector<float>& Dashes, float Offset)
        {
            float Whole = 0.0f;
            for (const float Dash : Dashes)
            {
                Whole += Dash;
            }
            if (Whole <= 0.0f)
            {
                return Shape;
            }
            FShape Out;
            int32 Index = 0;
            float Left = 0.0f;
            const auto Restart = [&]
            {
                // An odd number of lengths is gone through twice, so that dashes and gaps trade places.
                const float Around = Dashes.Num() % 2 == 0 ? Whole : Whole * 2.0f;
                float At = Math::FMod(Offset, Around);
                At += At < 0.0f ? Around : 0.0f;
                for (Index = 0; At >= Dashes[Index % Dashes.Num()]; ++Index)
                {
                    At -= Dashes[Index % Dashes.Num()];
                }
                Left = Dashes[Index % Dashes.Num()] - At;
            };
            Shape.ForEachPiece([&](FVector2 From, FVector2 To, bool bFirst)
            {
                if (bFirst)
                {
                    Restart();
                    Out.Move(From);
                }
                const float Length = Math::Length(To - From);
                for (float Done = 0.0f; Done < Length;)
                {
                    const float Step = Math::Min(Left, Length - Done);
                    Done += Step;
                    Left -= Step;
                    const FVector2 At = From + (To - From) * (Done / Length);
                    Index % 2 == 0 ? Out.Line(At) : Out.Move(At);
                    if (Left <= 0.0f)
                    {
                        ++Index;
                        Left = Dashes[Index % Dashes.Num()];
                        Out.Move(At);
                    }
                }
            });
            return Out;
        }

        FAffine ReadTransform(FStringView Text)
        {
            FAffine Out;
            while (!Text.IsEmpty())
            {
                const int32 Open = Text.Find('(');
                const int32 Close = Text.Find(')');
                if (Open < 0 || Close < Open)
                {
                    break;
                }
                FStringView Name = Text.Left(Open).TrimStartAndEnd();
                while (Name.StartsWith(","))
                {
                    Name = Name.RightChop(1).TrimStartAndEnd();
                }
                FNumbers In{ Text.Mid(Open + 1, Close - Open - 1) };
                float V[6] = {};
                int32 Count = 0;
                while (Count < 6 && In.Next(V[Count]))
                {
                    ++Count;
                }
                Text = Text.RightChop(Close + 1);
                if (IsName(Name, "matrix") && Count == 6)
                {
                    Out = Out * FAffine{ V[0], V[1], V[2], V[3], V[4], V[5] };
                }
                else if (IsName(Name, "translate"))
                {
                    Out = Out * FAffine{ .E = V[0], .F = V[1] };
                }
                else if (IsName(Name, "scale"))
                {
                    Out = Out * FAffine{ .A = V[0], .D = Count > 1 ? V[1] : V[0] };
                }
                else if (IsName(Name, "rotate"))
                {
                    const float Cos = Math::Cos(Math::Radians(V[0]));
                    const float Sin = Math::Sin(Math::Radians(V[0]));
                    Out = Out * FAffine{ .E = V[1], .F = V[2] } * FAffine{ Cos, Sin, -Sin, Cos } * FAffine{ .E = -V[1], .F = -V[2] };
                }
                else if (IsName(Name, "skewX"))
                {
                    Out = Out * FAffine{ .C = Math::Tan(Math::Radians(V[0])) };
                }
                else if (IsName(Name, "skewY"))
                {
                    Out = Out * FAffine{ .B = Math::Tan(Math::Radians(V[0])) };
                }
            }
            return Out;
        }

        // A percentage counts in Whole.
        float ReadLength(FStringView Text, float Whole, float Default)
        {
            float Number = 0.0f;
            FNumbers In{ Text };
            if (!In.Next(Number))
            {
                return Default;
            }
            const FStringView Unit = Text.RightChop(In.At).TrimStartAndEnd();
            constexpr float kInch = 96.0f;
            constexpr float kFont = 16.0f;
            return Number * (Unit == "%" ? Whole * 0.01f : Unit == "in" ? kInch : Unit == "cm" ? kInch / 2.54f : Unit == "mm" ? kInch / 25.4f
                : Unit == "pt" ? kInch / 72.0f : Unit == "pc" ? kInch / 6.0f : Unit == "em" || Unit == "rem" ? kFont : 1.0f);
        }

        // The area a shape covers, in pixels and out of straight lines.
        struct FOutline
        {
            TVector<FT_Vector>      Points;
            TVector<unsigned char>  Tags;
            TVector<unsigned short> Contours;
            FVector2                Pen{ 0.0f, 0.0f };
            bool                    bEvenOdd = false;

            static FT_Vector Place(FVector2 P)
            {
                return { FT_Pos(Math::Round(Math::Clamp(P.x, -kFarthestPixel, kFarthestPixel) * 64.0f)), FT_Pos(Math::Round(Math::Clamp(P.y, -kFarthestPixel, kFarthestPixel) * 64.0f)) };
            }

            void Line(FVector2 To)
            {
                if (Points.Num() < TNumericLimits<unsigned short>::Max())
                {
                    Points.Add(Place(To));
                    Tags.Add(FT_CURVE_TAG_ON);
                }
                Pen = To;
            }

            void End()
            {
                if (Points.Num() > 0 && (Contours.IsEmpty() || Contours.Last() != Points.Num() - 1))
                {
                    Contours.Add(static_cast<unsigned short>(Points.Num() - 1));
                }
            }

            void Move(FVector2 To)
            {
                End();
                Line(To);
            }

            // How many straight pieces stay close enough to a curve that bends by this much.
            static int32 CountPieces(float Bend)
            {
                constexpr float kLargestError = 0.02f;
                return Math::Clamp(int32(Math::Ceil(Math::Sqrt(Bend / (8.0f * kLargestError)))), 1, kMostCurvePieces);
            }

            void Conic(FVector2 A, FVector2 B)
            {
                const FVector2 From = Pen;
                const int32 Pieces = CountPieces(2.0f * Math::Length(From - A * 2.0f + B));
                for (int32 Piece = 1; Piece <= Pieces; ++Piece)
                {
                    Line(ConicAt(From, A, B, float(Piece) / float(Pieces)));
                }
            }

            void Cubic(FVector2 A, FVector2 B, FVector2 C)
            {
                const FVector2 From = Pen;
                const int32 Pieces = CountPieces(6.0f * Math::Max(Math::Length(From - A * 2.0f + B), Math::Length(A - B * 2.0f + C)));
                for (int32 Piece = 1; Piece <= Pieces; ++Piece)
                {
                    Line(CubicAt(From, A, B, C, float(Piece) / float(Pieces)));
                }
            }

            void Add(const FShape& Shape, const FAffine& Turn)
            {
                for (const FStep& Step : Shape.Steps)
                {
                    const auto At = [&](int32 Index) { return Turn.Apply(Step.Points[Index]); };
                    switch (Step.Kind)
                    {
                    case EStep::Move:  Move(At(0)); break;
                    case EStep::Line:  Line(At(0)); break;
                    case EStep::Conic: Conic(At(0), At(1)); break;
                    case EStep::Cubic: Cubic(At(0), At(1), At(2)); break;
                    case EStep::Close: break;
                    }
                }
                End();
            }

            NODISCARD FT_Outline View()
            {
                FT_Outline Out{};
                Out.n_contours = decltype(Out.n_contours)(Contours.Num());
                Out.n_points = decltype(Out.n_points)(Points.Num());
                Out.points = Points.GetData();
                Out.tags = reinterpret_cast<decltype(Out.tags)>(Tags.GetData());
                Out.contours = reinterpret_cast<decltype(Out.contours)>(Contours.GetData());
                Out.flags = bEvenOdd ? FT_OUTLINE_EVEN_ODD_FILL : FT_OUTLINE_NONE;
                return Out;
            }
        };

        struct FGradient
        {
            enum class ESpread : uint8 { Pad, Reflect, Repeat };

            TVector<FVector4> Ramp;
            // From a pixel to where the two points below are measured.
            FAffine           FromPixels;
            FVector2          From{ 0.0f, 0.0f };
            // The other end of a straight one, or the center of a round one that starts from From.
            FVector2          To{ 0.0f, 0.0f };
            float             Radius = 0.0f;
            ESpread           Spread = ESpread::Pad;
            bool              bRound = false;

            NODISCARD FVector4 At(int32 X, int32 Y) const
            {
                const FVector2 P = FromPixels.Apply(FVector2(float(X) + 0.5f, float(Y) + 0.5f)) - From;
                float T = 0.0f;
                if (!bRound)
                {
                    const FVector2 Way = To - From;
                    const float Length = Math::Dot(Way, Way);
                    T = Length > 0.0f ? Math::Dot(P, Way) / Length : 1.0f;
                }
                else
                {
                    // How far along the ray from the focus through the pixel, where the edge of the circle is one.
                    const FVector2 Away = To - From;
                    const float A = Math::Dot(P, P);
                    const float B = Math::Dot(P, Away);
                    const float C = Radius * Radius - Math::Dot(Away, Away);
                    const float Root = Math::Sqrt(Math::Max(B * B + A * C, 0.0f));
                    T = B + Root > 0.0f ? A / (B + Root) : A > 0.0f ? 1.0f : 0.0f;
                }
                if (Spread == ESpread::Repeat)
                {
                    T -= Math::Floor(T);
                }
                else if (Spread == ESpread::Reflect)
                {
                    T = Math::Abs(T - 2.0f * Math::Floor(T * 0.5f + 0.5f));
                }
                return Ramp[int32(Math::Clamp(T, 0.0f, 1.0f) * float(kRampSteps - 1) + 0.5f)];
            }
        };

        struct FPaintSource
        {
            enum class EKind : uint8 { None, Color, Reference };

            EKind    Kind = EKind::None;
            FUIColor Color = UIColors::Black;
            FName    Reference;
        };

        // Everything a shape takes over from what is around it.
        struct FInk
        {
            FPaintSource           Fill{ .Kind = FPaintSource::EKind::Color };
            FPaintSource           Stroke;
            FUIColor               Current = UIColors::Black;
            TVector<float>         Dashes;
            float                  FillOpacity = 1.0f;
            float                  StrokeOpacity = 1.0f;
            float                  StrokeWidth = 1.0f;
            float                  MiterLimit = 4.0f;
            float                  DashOffset = 0.0f;
            FT_Stroker_LineCap     Cap = FT_STROKER_LINECAP_BUTT;
            FT_Stroker_LineJoin    Join = FT_STROKER_LINEJOIN_MITER_FIXED;
            bool                   bEvenOdd = false;
            bool                   bClipEvenOdd = false;
            bool                   bVisible = true;
        };

        // What only counts for the element it stands on.
        struct FOwnInk
        {
            FAffine  Transform;
            FName    Clip;
            FName    Mask;
            FUIColor StopColor = UIColors::Black;
            float    StopOpacity = 1.0f;
            float    Opacity = 1.0f;
            bool     bShown = true;
        };

        // The name in url(#name), or in a plain #name.
        FName ReadReference(FStringView Text)
        {
            const int32 Hash = Text.Find('#');
            if (Hash < 0)
            {
                return {};
            }
            Text = Text.RightChop(Hash + 1);
            const int32 End = Text.FindFirstOf(")\"' ");
            return FName(End < 0 ? Text : Text.Left(End));
        }

        const FString* FindReference(const FUIMarkupNode& Node)
        {
            const FString* Found = Node.FindAttribute(FName("href"));
            return Found ? Found : Node.FindAttribute(FName("xlink:href"));
        }

        float ReadShare(FStringView Text) { return Math::Clamp(ReadLength(Text, 1.0f, 1.0f), 0.0f, 1.0f); }
    }

    // Goes over the shapes of a drawing once, to paint them or to find out how much room they take.
    class FUIDrawingPen
    {
    public:

        FUIDrawingPen(const FUIDrawing& InDrawing, FUIntVector2 InPixels) : Drawing(InDrawing), Pixels(InPixels)
        {
            FT_Init_FreeType(&Library);
            FT_Stroker_New(Library, &Stroker);
            Canvas.SetNum(int32(Pixels.x * Pixels.y * 4));
        }

        ~FUIDrawingPen()
        {
            FT_Stroker_Done(Stroker);
            FT_Done_FreeType(Library);
        }

        FUIDrawingPen(const FUIDrawingPen&) = delete;
        FUIDrawingPen& operator=(const FUIDrawingPen&) = delete;

        // Maps a view to a size the way preserveAspectRatio asks for.
        static FAffine Fit(const FVector4& View, FVector2 Size, FStringView How)
        {
            if (View.z <= 0.0f || View.w <= 0.0f)
            {
                return {};
            }
            FVector2 Scale(Size.x / View.z, Size.y / View.w);
            FVector2 Place(0.0f, 0.0f);
            if (!How.Contains("none"))
            {
                const float Even = How.Contains("slice") ? Math::Max(Scale.x, Scale.y) : Math::Min(Scale.x, Scale.y);
                Scale = FVector2(Even, Even);
                const FVector2 Left = Size - FVector2(View.z, View.w) * Even;
                Place = Left * FVector2(How.Contains("xMin") ? 0.0f : How.Contains("xMax") ? 1.0f : 0.5f, How.Contains("YMin") ? 0.0f : How.Contains("YMax") ? 1.0f : 0.5f);
            }
            return FAffine{ .E = Place.x, .F = Place.y } * FAffine{ .A = Scale.x, .D = Scale.y } * FAffine{ .E = -View.x, .F = -View.y };
        }

        void Paint(const FAffine& Turn)
        {
            const FUIMarkupNode& Root = Drawing.Root;
            FInk Ink;
            Layered(Root, Ink, Turn, FVector2(Drawing.View.z, Drawing.View.w), 0, [&](const FInk& Inner, const FAffine& Within)
            {
                for (const FUIMarkupNode& Child : Root.Children)
                {
                    Walk(Child, Inner, Within, FVector2(Drawing.View.z, Drawing.View.w), 1);
                }
            });
        }

        // What Paint would cover, in the numbers of the view.
        NODISCARD FVector4 Measure()
        {
            bMeasuring = true;
            Paint({});
            return Most.x < Least.x ? FVector4(0.0f, 0.0f, 0.0f, 0.0f) : FVector4(Least.x, Least.y, Most.x - Least.x, Most.y - Least.y);
        }

        TVector<uint8> Canvas;

    private:

        void ReadStyle(const FUIMarkupNode& Node, FInk& Ink, FOwnInk& Own) const
        {
            for (const FUIAttribute& Attribute : Node.Attributes)
            {
                ReadProperty(*Attribute.Name, Attribute.Value, Ink, Own);
            }
            const auto ReadAll = [&](FStringView Declarations)
            {
                StringUtils::ForEachPart(Declarations, ';', [&](FStringView Part)
                {
                    const int32 Colon = Part.Find(':');
                    if (Colon > 0)
                    {
                        FStringView Value = Part.RightChop(Colon + 1).TrimStartAndEnd();
                        const int32 Important = Value.Find('!');
                        ReadProperty(Part.Left(Colon).TrimStartAndEnd(), Important < 0 ? Value : Value.Left(Important).TrimStartAndEnd(), Ink, Own);
                    }
                    return true;
                });
            };
            if (!Drawing.Rules.IsEmpty())
            {
                const FString* Id = Node.FindAttribute(FName("id"));
                const FString* Classes = Node.FindAttribute(FName("class"));
                for (const FUIDrawing::FRule& Rule : Drawing.Rules)
                {
                    bool bClass = Rule.Class.IsNone();
                    if (!bClass && Classes)
                    {
                        StringUtils::ForEachPart(*Classes, ' ', [&](FStringView Part) { bClass |= FName(Part) == Rule.Class; return !bClass; });
                    }
                    if (bClass && (Rule.Tag.IsNone() || Rule.Tag == Node.Tag) && (Rule.Id.IsNone() || (Id && FName(*Id) == Rule.Id)))
                    {
                        ReadAll(Rule.Declarations);
                    }
                }
            }
            if (const FString* Style = Node.FindAttribute(FName("style")))
            {
                ReadAll(*Style);
            }
        }

        void ReadProperty(FStringView Name, FStringView Value, FInk& Ink, FOwnInk& Own) const
        {
            if (Value == "inherit")
            {
                return;
            }
            const auto ReadColor = [&](FUIColor& Out)
            {
                if (IsName(Value, "currentcolor"))
                {
                    Out = Ink.Current;
                    return true;
                }
                return UIStyle::ParseColor(Value, Out);
            };
            const auto ReadPaint = [&](FPaintSource& Out)
            {
                if (Value.StartsWith("url("))
                {
                    Out.Kind = FPaintSource::EKind::Reference;
                    Out.Reference = ReadReference(Value);
                }
                else if (IsName(Value, "none") || ReadColor(Out.Color))
                {
                    Out.Kind = IsName(Value, "none") ? FPaintSource::EKind::None : FPaintSource::EKind::Color;
                }
            };
            if (IsName(Name, "fill"))                   { ReadPaint(Ink.Fill); }
            else if (IsName(Name, "stroke"))            { ReadPaint(Ink.Stroke); }
            else if (IsName(Name, "color"))             { ReadColor(Ink.Current); }
            else if (IsName(Name, "fill-opacity"))      { Ink.FillOpacity = ReadShare(Value); }
            else if (IsName(Name, "stroke-opacity"))    { Ink.StrokeOpacity = ReadShare(Value); }
            else if (IsName(Name, "stroke-width"))      { Ink.StrokeWidth = ReadLength(Value, (Drawing.View.z + Drawing.View.w) * 0.5f, 1.0f); }
            else if (IsName(Name, "stroke-miterlimit")) { Ink.MiterLimit = Math::Max(ReadLength(Value, 1.0f, 4.0f), 1.0f); }
            else if (IsName(Name, "stroke-dashoffset")) { Ink.DashOffset = ReadLength(Value, (Drawing.View.z + Drawing.View.w) * 0.5f, 0.0f); }
            else if (IsName(Name, "stroke-linecap"))    { Ink.Cap = IsName(Value, "round") ? FT_STROKER_LINECAP_ROUND : IsName(Value, "square") ? FT_STROKER_LINECAP_SQUARE : FT_STROKER_LINECAP_BUTT; }
            else if (IsName(Name, "stroke-linejoin"))   { Ink.Join = IsName(Value, "round") ? FT_STROKER_LINEJOIN_ROUND : IsName(Value, "bevel") ? FT_STROKER_LINEJOIN_BEVEL : FT_STROKER_LINEJOIN_MITER_FIXED; }
            else if (IsName(Name, "stroke-dasharray"))
            {
                Ink.Dashes.Reset();
                FNumbers In{ Value };
                for (float Dash = 0.0f; In.Next(Dash);)
                {
                    Ink.Dashes.Add(Math::Max(Dash, 0.0f));
                    while (In.At < Value.Len() && Value[In.At] != ' ' && Value[In.At] != ',')
                    {
                        ++In.At;
                    }
                }
            }
            else if (IsName(Name, "fill-rule"))         { Ink.bEvenOdd = IsName(Value, "evenodd"); }
            else if (IsName(Name, "clip-rule"))         { Ink.bClipEvenOdd = IsName(Value, "evenodd"); }
            else if (IsName(Name, "visibility"))        { Ink.bVisible = IsName(Value, "visible"); }
            else if (IsName(Name, "display"))           { Own.bShown = !IsName(Value, "none"); }
            else if (IsName(Name, "opacity"))           { Own.Opacity = ReadShare(Value); }
            else if (IsName(Name, "clip-path"))         { Own.Clip = ReadReference(Value); }
            else if (IsName(Name, "mask"))              { Own.Mask = ReadReference(Value); }
            else if (IsName(Name, "transform"))         { Own.Transform = ReadTransform(Value); }
            else if (IsName(Name, "stop-color"))        { ReadColor(Own.StopColor); }
            else if (IsName(Name, "stop-opacity"))      { Own.StopOpacity = ReadShare(Value); }
        }

        static bool ReadShape(const FUIMarkupNode& Node, FVector2 Room, FShape& Out)
        {
            const auto Get = [&](const char* Name, float Whole, float Default = 0.0f)
            {
                const FString* Text = Node.FindAttribute(FName(Name));
                return Text ? ReadLength(*Text, Whole, Default) : Default;
            };
            const auto GetText = [&](const char* Name)
            {
                const FString* Text = Node.FindAttribute(FName(Name));
                return Text ? Text->View() : FStringView();
            };
            const float Across = Math::Sqrt((Room.x * Room.x + Room.y * Room.y) * 0.5f);
            const FStringView Tag(*Node.Tag);
            if (IsName(Tag, "path"))
            {
                Out.Read(GetText("d"));
            }
            else if (IsName(Tag, "rect"))
            {
                const float RadiusX = Get("rx", Room.x, -1.0f);
                const float RadiusY = Get("ry", Room.y, -1.0f);
                Out.Rect(FVector2(Get("x", Room.x), Get("y", Room.y)), FVector2(Get("width", Room.x), Get("height", Room.y)),
                    FVector2(Math::Max(RadiusX < 0.0f ? RadiusY : RadiusX, 0.0f), Math::Max(RadiusY < 0.0f ? RadiusX : RadiusY, 0.0f)));
            }
            else if (IsName(Tag, "circle") || IsName(Tag, "ellipse"))
            {
                const float Radius = Get("r", Across);
                Out.Ellipse(FVector2(Get("cx", Room.x), Get("cy", Room.y)), IsName(Tag, "circle") ? FVector2(Radius, Radius) : FVector2(Get("rx", Room.x), Get("ry", Room.y)));
            }
            else if (IsName(Tag, "line"))
            {
                Out.Move(FVector2(Get("x1", Room.x), Get("y1", Room.y)));
                Out.Line(FVector2(Get("x2", Room.x), Get("y2", Room.y)));
            }
            else if (IsName(Tag, "polyline") || IsName(Tag, "polygon"))
            {
                Out.ReadPoints(GetText("points"), IsName(Tag, "polygon"));
            }
            else
            {
                return false;
            }
            return true;
        }

        void Walk(const FUIMarkupNode& Node, const FInk& Outer, const FAffine& Turn, FVector2 Room, int32 Depth)
        {
            if (Node.Tag.IsNone() || Depth > kDeepestShape)
            {
                return;
            }
            const FStringView Tag(*Node.Tag);
            FShape Shape;
            if (ReadShape(Node, Room, Shape))
            {
                if (!Shape.Steps.IsEmpty())
                {
                    Layered(Node, Outer, Turn, Room, Depth, [&](const FInk& Ink, const FAffine& Within) { PaintShape(Shape, Ink, Within, Room); });
                }
                return;
            }
            const auto GoInside = [&](const FUIMarkupNode& Inside, const FInk& Ink, const FAffine& Within, FVector2 Space)
            {
                for (const FUIMarkupNode& Child : Inside.Children)
                {
                    Walk(Child, Ink, Within, Space, Depth + 1);
                }
            };
            const auto Get = [&](const FUIMarkupNode& From, const char* Name, float Whole, float Default)
            {
                const FString* Text = From.FindAttribute(FName(Name));
                return Text ? ReadLength(*Text, Whole, Default) : Default;
            };
            // Gives something with a view of its own the place that Frame asks for.
            const auto GoIntoView = [&](const FUIMarkupNode& Inside, const FUIMarkupNode& Frame, const FInk& Ink, FAffine Within)
            {
                const FVector2 Extent(Get(Frame, "width", Room.x, Room.x), Get(Frame, "height", Room.y, Room.y));
                FVector4 View(0.0f, 0.0f, Extent.x, Extent.y);
                if (const FString* Box = Inside.FindAttribute(FName("viewBox")))
                {
                    FNumbers In{ *Box };
                    std::ignore = In.Next(View.x) && In.Next(View.y) && In.Next(View.z) && In.Next(View.w);
                }
                const FString* How = Inside.FindAttribute(FName("preserveAspectRatio"));
                GoInside(Inside, Ink, Within * Fit(View, Extent, How ? How->View() : FStringView()), FVector2(View.z, View.w));
            };
            if (IsName(Tag, "g") || IsName(Tag, "a") || IsName(Tag, "switch"))
            {
                Layered(Node, Outer, Turn, Room, Depth, [&](const FInk& Ink, const FAffine& Within) { GoInside(Node, Ink, Within, Room); });
            }
            else if (IsName(Tag, "svg"))
            {
                Layered(Node, Outer, Turn, Room, Depth, [&](const FInk& Ink, const FAffine& Within)
                {
                    GoIntoView(Node, Node, Ink, Within * FAffine{ .E = Get(Node, "x", Room.x, 0.0f), .F = Get(Node, "y", Room.y, 0.0f) });
                });
            }
            else if (IsName(Tag, "use"))
            {
                const FString* Reference = FindReference(Node);
                const FUIMarkupNode* Target = Reference ? Drawing.Ids.FindRef(ReadReference(*Reference)) : nullptr;
                if (!Target)
                {
                    return;
                }
                Layered(Node, Outer, Turn, Room, Depth, [&](const FInk& Ink, FAffine Within)
                {
                    Within = Within * FAffine{ .E = Get(Node, "x", Room.x, 0.0f), .F = Get(Node, "y", Room.y, 0.0f) };
                    if (IsName(*Target->Tag, "symbol"))
                    {
                        Layered(*Target, Ink, Within, Room, Depth, [&](const FInk& Inner, const FAffine& There) { GoIntoView(*Target, Node, Inner, There); });
                    }
                    else
                    {
                        Walk(*Target, Ink, Within, Room, Depth + 1);
                    }
                });
            }
        }

        // Reads the style of a node and lets Function paint with it, on a canvas of its own when the result has to be faded or cut.
        template<typename F>
        void Layered(const FUIMarkupNode& Node, const FInk& Outer, const FAffine& Turn, FVector2 Room, int32 Depth, F&& Function)
        {
            FInk Ink = Outer;
            FOwnInk Own;
            ReadStyle(Node, Ink, Own);
            if (!Own.bShown)
            {
                return;
            }
            const FAffine Within = Turn * Own.Transform;
            const FUIMarkupNode* Clip = Own.Clip.IsNone() ? nullptr : Drawing.Ids.FindRef(Own.Clip);
            const FUIMarkupNode* Mask = Own.Mask.IsNone() ? nullptr : Drawing.Ids.FindRef(Own.Mask);
            if (bMeasuring || (Own.Opacity >= 1.0f && !Clip && !Mask))
            {
                Function(Ink, Within);
                return;
            }
            const auto OnOwnCanvas = [&](auto&& Paint)
            {
                TVector<uint8> Below;
                Below.SetNum(Canvas.Num());
                std::swap(Below, Canvas);
                Paint();
                std::swap(Below, Canvas);
                return Below;
            };
            TVector<uint8> Layer = OnOwnCanvas([&] { Function(Ink, Within); });
            const auto CutWith = [&](const FUIMarkupNode& Shapes, bool bLight)
            {
                if (Depth > kDeepestShape)
                {
                    return;
                }
                const TVector<uint8> Cut = OnOwnCanvas([&]
                {
                    FInk Fresh;
                    FOwnInk Ignored;
                    ReadStyle(Shapes, Fresh, Ignored);
                    const bool bWasClipping = std::exchange(bClipping, !bLight);
                    for (const FUIMarkupNode& Child : Shapes.Children)
                    {
                        Walk(Child, Fresh, Within * Ignored.Transform, Room, Depth + 1);
                    }
                    bClipping = bWasClipping;
                });
                for (int32 At = 0; At < Layer.Num(); At += 4)
                {
                    const uint32 Share = bLight ? (uint32(Cut[At]) * 54 + uint32(Cut[At + 1]) * 183 + uint32(Cut[At + 2]) * 19) >> 8 : Cut[At + 3];
                    for (int32 Channel = 0; Channel < 4; ++Channel)
                    {
                        Layer[At + Channel] = uint8((uint32(Layer[At + Channel]) * Share + 127) / 255);
                    }
                }
            };
            if (Clip)
            {
                CutWith(*Clip, false);
            }
            if (Mask)
            {
                CutWith(*Mask, true);
            }
            for (int32 At = 0; At < Layer.Num(); At += 4)
            {
                if (Layer[At + 3] != 0)
                {
                    const float Share = Own.Opacity / 255.0f;
                    Blend(At, FVector4(float(Layer[At]) * Share, float(Layer[At + 1]) * Share, float(Layer[At + 2]) * Share, float(Layer[At + 3]) * Share));
                }
            }
        }

        // Color is multiplied with its alpha and runs to one.
        void Blend(int32 At, const FVector4& Color)
        {
            const float Below = 1.0f - Color.w;
            for (int32 Channel = 0; Channel < 4; ++Channel)
            {
                Canvas[At + Channel] = uint8(Math::Min(Color[Channel] * 255.0f + float(Canvas[At + Channel]) * Below + 0.5f, 255.0f));
            }
        }

        void PaintShape(const FShape& Shape, const FInk& Ink, const FAffine& Turn, FVector2 Room)
        {
            if (!Ink.bVisible)
            {
                return;
            }
            if (bClipping)
            {
                FOutline Outline;
                Outline.bEvenOdd = Ink.bClipEvenOdd;
                Outline.Add(Shape, Turn);
                Cover(Outline, [](int32, int32) { return FVector4(1.0f, 1.0f, 1.0f, 1.0f); });
                return;
            }
            if (Ink.Fill.Kind != FPaintSource::EKind::None)
            {
                FOutline Outline;
                Outline.bEvenOdd = Ink.bEvenOdd;
                Outline.Add(Shape, Turn);
                CoverWith(Outline, Ink.Fill, Ink.FillOpacity, Shape, Turn, Room);
            }
            if (Ink.Stroke.Kind != FPaintSource::EKind::None && Ink.StrokeWidth > 0.0f)
            {
                FOutline Outline;
                Trace(Ink.Dashes.IsEmpty() ? Shape : MakeDashes(Shape, Ink.Dashes, Ink.DashOffset), Ink, Turn, Outline);
                CoverWith(Outline, Ink.Stroke, Ink.StrokeOpacity, Shape, Turn, Room);
            }
        }

        // Turns a line with a width into the area it covers.
        void Trace(const FShape& Shape, const FInk& Ink, const FAffine& Turn, FOutline& Out)
        {
            // The line is made about as large as it shows, and what the transform does besides that comes after.
            const float Scale = Math::Sqrt(Math::Abs(Turn.Determinant()));
            if (Scale <= 0.0f)
            {
                return;
            }
            FT_Stroker_Set(Stroker, FT_Fixed(Math::Max(Ink.StrokeWidth * Scale * 0.5f * 64.0f, 1.0f)), Ink.Cap, Ink.Join, FT_Fixed(Ink.MiterLimit * 65536.0f));
            const auto Place = [&](FVector2 P) { return FOutline::Place(P * Scale); };
            bool bOpen = false;
            const auto End = [&]
            {
                if (bOpen)
                {
                    FT_Stroker_EndSubPath(Stroker);
                }
                bOpen = false;
            };
            for (int32 Index = 0; Index < Shape.Steps.Num(); ++Index)
            {
                const FStep& Step = Shape.Steps[Index];
                FT_Vector P[3];
                for (int32 Point = 0; Point < NumPoints(Step.Kind); ++Point)
                {
                    P[Point] = Place(Step.Points[Point]);
                }
                switch (Step.Kind)
                {
                case EStep::Move:
                {
                    End();
                    int32 Last = Index + 1;
                    while (Last < Shape.Steps.Num() && Shape.Steps[Last].Kind != EStep::Move && Shape.Steps[Last].Kind != EStep::Close)
                    {
                        ++Last;
                    }
                    FT_Stroker_BeginSubPath(Stroker, &P[0], Last >= Shape.Steps.Num() || Shape.Steps[Last].Kind != EStep::Close);
                    bOpen = true;
                    break;
                }
                case EStep::Line:  FT_Stroker_LineTo(Stroker, &P[0]); break;
                case EStep::Conic: FT_Stroker_ConicTo(Stroker, &P[0], &P[1]); break;
                case EStep::Cubic: FT_Stroker_CubicTo(Stroker, &P[0], &P[1], &P[2]); break;
                case EStep::Close: End(); break;
                }
            }
            End();

            FT_UInt Points = 0;
            FT_UInt Contours = 0;
            if (FT_Stroker_GetCounts(Stroker, &Points, &Contours) != 0 || Points == 0 || Points > TNumericLimits<unsigned short>::Max())
            {
                return;
            }
            FT_Outline Traced;
            if (FT_Outline_New(Library, Points, FT_Int(Contours), &Traced) != 0)
            {
                return;
            }
            Traced.n_points = 0;
            Traced.n_contours = 0;
            FT_Stroker_Export(Stroker, &Traced);
            struct FTarget
            {
                FOutline& Out;
                FAffine   Turn;
                NODISCARD FVector2 At(const FT_Vector* P) const { return Turn.Apply(FVector2(float(P->x), float(P->y))); }
            } Target{ Out, Turn * FAffine{ .A = 1.0f / (64.0f * Scale), .D = 1.0f / (64.0f * Scale) } };
            FT_Outline_Funcs Steps{};
            Steps.move_to = [](const FT_Vector* To, void* User) { const auto& T = *static_cast<FTarget*>(User); T.Out.Move(T.At(To)); return 0; };
            Steps.line_to = [](const FT_Vector* To, void* User) { const auto& T = *static_cast<FTarget*>(User); T.Out.Line(T.At(To)); return 0; };
            Steps.conic_to = [](const FT_Vector* A, const FT_Vector* To, void* User) { const auto& T = *static_cast<FTarget*>(User); T.Out.Conic(T.At(A), T.At(To)); return 0; };
            Steps.cubic_to = [](const FT_Vector* A, const FT_Vector* B, const FT_Vector* To, void* User) { const auto& T = *static_cast<FTarget*>(User); T.Out.Cubic(T.At(A), T.At(B), T.At(To)); return 0; };
            FT_Outline_Decompose(&Traced, &Steps, &Target);
            Out.End();
            FT_Outline_Done(Library, &Traced);
        }

        void CoverWith(FOutline& Outline, const FPaintSource& Source, float Opacity, const FShape& Shape, const FAffine& Turn, FVector2 Room)
        {
            FUIColor Color = Source.Color;
            if (Source.Kind == FPaintSource::EKind::Reference && !bMeasuring)
            {
                FGradient Gradient;
                const FUIMarkupNode* Node = Drawing.Ids.FindRef(Source.Reference);
                if (!Node || !ReadGradient(*Node, Shape.Bounds(), Turn, Room, Gradient))
                {
                    return;
                }
                Cover(Outline, [&](int32 X, int32 Y) { return Gradient.At(X, Y) * Opacity; });
                return;
            }
            const float Alpha = float(Color.A) / 255.0f * Opacity;
            const FVector4 Flat(float(Color.R) / 255.0f * Alpha, float(Color.G) / 255.0f * Alpha, float(Color.B) / 255.0f * Alpha, Alpha);
            Cover(Outline, [&](int32, int32) { return Flat; });
        }

        // Calls ColorAt(X, Y) for every pixel the outline touches.
        template<typename F>
        void Cover(FOutline& Outline, F&& ColorAt)
        {
            if (Outline.Contours.IsEmpty())
            {
                return;
            }
            if (bMeasuring)
            {
                for (const FT_Vector& Point : Outline.Points)
                {
                    const FVector2 At(float(Point.x) / 64.0f, float(Point.y) / 64.0f);
                    Least = Math::Min(Least, At);
                    Most = Math::Max(Most, At);
                }
                return;
            }
            struct FTarget { FUIDrawingPen* Pen; std::remove_reference_t<F>* Color; } Target{ this, &ColorAt };
            FT_Raster_Params Params{};
            Params.flags = FT_RASTER_FLAG_AA | FT_RASTER_FLAG_DIRECT | FT_RASTER_FLAG_CLIP;
            Params.clip_box = { 0, 0, FT_Pos(Pixels.x), FT_Pos(Pixels.y) };
            Params.user = &Target;
            Params.gray_spans = [](int Y, int Count, const FT_Span* Spans, void* User)
            {
                const FTarget& Target = *static_cast<FTarget*>(User);
                FUIDrawingPen& Pen = *Target.Pen;
                if (Y < 0 || Y >= int(Pen.Pixels.y))
                {
                    return;
                }
                for (int Index = 0; Index < Count; ++Index)
                {
                    const FT_Span& Span = Spans[Index];
                    const int32 Last = Math::Min(int32(Span.x) + int32(Span.len), int32(Pen.Pixels.x));
                    for (int32 X = Math::Max(int32(Span.x), 0); X < Last; ++X)
                    {
                        Pen.Blend((Y * int32(Pen.Pixels.x) + X) * 4, (*Target.Color)(X, Y) * (float(Span.coverage) / 255.0f));
                    }
                }
            };
            FT_Outline View = Outline.View();
            FT_Outline_Render(Library, &View, &Params);
        }

        bool ReadGradient(const FUIMarkupNode& Node, const FVector4& Bounds, const FAffine& Turn, FVector2 Room, FGradient& Out) const
        {
            Out.bRound = IsName(*Node.Tag, "radialGradient");
            if (!Out.bRound && !IsName(*Node.Tag, "linearGradient"))
            {
                return false;
            }
            // What one leaves out it takes from the one it refers to.
            TVector<const FUIMarkupNode*, 4> Chain;
            for (const FUIMarkupNode* Link = &Node; Link && Chain.Num() < 8 && !Chain.Contains(Link);)
            {
                Chain.Add(Link);
                const FString* Next = FindReference(*Link);
                Link = Next ? Drawing.Ids.FindRef(ReadReference(*Next)) : nullptr;
            }
            const auto Find = [&](const char* Name) -> FStringView
            {
                for (const FUIMarkupNode* Link : Chain)
                {
                    if (const FString* Text = Link->FindAttribute(FName(Name)))
                    {
                        return *Text;
                    }
                }
                return {};
            };
            const bool bOnPage = IsName(Find("gradientUnits"), "userSpaceOnUse");
            const FVector2 Whole = bOnPage ? Room : FVector2(1.0f, 1.0f);
            const auto Get = [&](const char* Name, float Of, float Default)
            {
                const FStringView Text = Find(Name);
                return Text.IsEmpty() ? Default * Of : ReadLength(Text, Of, Default * Of);
            };
            FAffine Space = Turn;
            if (!bOnPage)
            {
                if (Bounds.z <= 0.0f || Bounds.w <= 0.0f)
                {
                    return false;
                }
                Space = Space * FAffine{ Bounds.z, 0.0f, 0.0f, Bounds.w, Bounds.x, Bounds.y };
            }
            Out.FromPixels = (Space * ReadTransform(Find("gradientTransform"))).Inverse();
            if (Out.bRound)
            {
                Out.To = FVector2(Get("cx", Whole.x, 0.5f), Get("cy", Whole.y, 0.5f));
                Out.From = FVector2(Find("fx").IsEmpty() ? Out.To.x : Get("fx", Whole.x, 0.5f), Find("fy").IsEmpty() ? Out.To.y : Get("fy", Whole.y, 0.5f));
                Out.Radius = Get("r", Math::Sqrt((Whole.x * Whole.x + Whole.y * Whole.y) * 0.5f), 0.5f);
                // A focus outside of the circle moves to its edge.
                const FVector2 Away = Out.From - Out.To;
                const float Distance = Math::Length(Away);
                constexpr float kInside = 0.999f;
                if (Distance > Out.Radius * kInside)
                {
                    Out.From = Out.To + Away * (Out.Radius * kInside / Distance);
                }
            }
            else
            {
                Out.From = FVector2(Get("x1", Whole.x, 0.0f), Get("y1", Whole.y, 0.0f));
                Out.To = FVector2(Get("x2", Whole.x, 1.0f), Get("y2", Whole.y, 0.0f));
            }
            const FStringView Spread = Find("spreadMethod");
            Out.Spread = IsName(Spread, "reflect") ? FGradient::ESpread::Reflect : IsName(Spread, "repeat") ? FGradient::ESpread::Repeat : FGradient::ESpread::Pad;

            struct FStop { float At; FVector4 Color; };
            TVector<FStop, 8> Stops;
            for (const FUIMarkupNode* Link : Chain)
            {
                for (const FUIMarkupNode& Child : Link->Children)
                {
                    if (Child.Tag == FName("stop"))
                    {
                        FInk Ink;
                        FOwnInk Own;
                        ReadStyle(Child, Ink, Own);
                        const FString* At = Child.FindAttribute(FName("offset"));
                        const float Place = At ? ReadShare(*At) : 0.0f;
                        Stops.Add({ Stops.IsEmpty() ? Place : Math::Max(Place, Stops.Last().At),
                            FVector4(float(Own.StopColor.R), float(Own.StopColor.G), float(Own.StopColor.B), float(Own.StopColor.A) * Own.StopOpacity) * (1.0f / 255.0f) });
                    }
                }
                if (!Stops.IsEmpty())
                {
                    break;
                }
            }
            if (Stops.IsEmpty())
            {
                return false;
            }
            Out.Ramp.SetNum(kRampSteps);
            for (int32 Step = 0; Step < kRampSteps; ++Step)
            {
                const float T = float(Step) / float(kRampSteps - 1);
                int32 Next = 0;
                while (Next < Stops.Num() && Stops[Next].At <= T)
                {
                    ++Next;
                }
                const FStop& After = Stops[Math::Min(Next, Stops.Num() - 1)];
                const FStop& Before = Stops[Math::Max(Next - 1, 0)];
                const float Span = After.At - Before.At;
                const FVector4 Color = Before.Color + (After.Color - Before.Color) * (Span > 0.0f ? Math::Clamp((T - Before.At) / Span, 0.0f, 1.0f) : 0.0f);
                Out.Ramp[Step] = FVector4(Color.x * Color.w, Color.y * Color.w, Color.z * Color.w, Color.w);
            }
            return true;
        }

        const FUIDrawing& Drawing;
        FUIntVector2      Pixels;
        FT_Library        Library = nullptr;
        FT_Stroker        Stroker = nullptr;
        FVector2          Least{ FLT_MAX, FLT_MAX };
        FVector2          Most{ -FLT_MAX, -FLT_MAX };
        bool              bMeasuring = false;
        // Whether shapes only say what stays, whatever their colors.
        bool              bClipping = false;
    };

    TSharedPtr<const FUIDrawing> FUIDrawing::Parse(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out)
    {
        const TSharedPtr<const FUIMarkup> Markup = FUIMarkup::ParseFragment(Text, Path, Out);
        const int32 Index = Markup->Body.Children.IndexOfByPredicate([](const FUIMarkupNode& Node) { return Node.Tag == FName("svg"); });
        if (Index < 0)
        {
            Out.Add({ true, Format("There is no svg tag in {}", Path) });
            return nullptr;
        }
        return Make(Markup->Body.Children[Index], Path, Out);
    }

    TSharedPtr<const FUIDrawing> FUIDrawing::Make(FUIMarkupNode Root, FName Path, TVector<FUIDiagnostic>& Out)
    {
        auto Drawing = MakeShared<FUIDrawing>();
        Drawing->Root = std::move(Root);

        const auto ReadRules = [&](FStringView Sheet)
        {
            constexpr FStringView kData = "<![CDATA[";
            const int32 Data = Sheet.Find(kData);
            Sheet = Data < 0 ? Sheet : Sheet.RightChop(Data + kData.Len());
            while (!Sheet.IsEmpty())
            {
                const int32 Open = Sheet.Find('{');
                const int32 Close = Sheet.Find('}', Math::Max(Open, 0));
                if (Open < 0 || Close < 0)
                {
                    return;
                }
                StringUtils::ForEachPart(Sheet.Left(Open), ',', [&](FStringView Selector)
                {
                    Selector = Selector.TrimStartAndEnd();
                    FRule Rule;
                    const int32 Mark = Selector.FindFirstOf(".#");
                    const FStringView Tag = Mark < 0 ? Selector : Selector.Left(Mark);
                    Rule.Tag = Tag.IsEmpty() || Tag == "*" ? FName() : FName(Tag);
                    if (Mark >= 0)
                    {
                        (Selector[Mark] == '.' ? Rule.Class : Rule.Id) = FName(Selector.RightChop(Mark + 1));
                    }
                    Rule.Declarations = FString(Sheet.Mid(Open + 1, Close - Open - 1));
                    Drawing->Rules.Add(std::move(Rule));
                    return true;
                });
                Sheet = Sheet.RightChop(Close + 1);
            }
        };
        TVector<FName> Unknown;
        const auto Visit = [&](auto&& Self, const FUIMarkupNode& Node) -> void
        {
            if (const FString* Id = Node.FindAttribute(FName("id")))
            {
                Drawing->Ids.FindOrAdd(FName(*Id)) = &Node;
            }
            const FStringView Tag(*Node.Tag);
            if (IsName(Tag, "style"))
            {
                ReadRules(Node.Text);
                for (const FUIMarkupNode& Child : Node.Children)
                {
                    ReadRules(Child.Text);
                }
            }
            for (const char* Missing : { "text", "image", "pattern", "filter", "foreignObject", "marker", "animate", "animateTransform" })
            {
                if (IsName(Tag, Missing) && !Unknown.Contains(Node.Tag))
                {
                    Unknown.Add(Node.Tag);
                    Out.Add({ false, Format("'{}' is not drawn in {}", Missing, Path) });
                }
            }
            for (const FUIMarkupNode& Child : Node.Children)
            {
                Self(Self, Child);
            }
        };
        Visit(Visit, Drawing->Root);

        // Without a size of its own a drawing is as large as its view, and without either as browsers have it.
        constexpr FVector2 kUsualSize(300.0f, 150.0f);
        const auto Side = [&](const char* Name)
        {
            const FString* Text = Drawing->Root.FindAttribute(FName(Name));
            return Text && !Text->Contains("%") ? ReadLength(*Text, 0.0f, 0.0f) : 0.0f;
        };
        FVector2 Given(Side("width"), Side("height"));
        FVector4& View = Drawing->View;
        if (const FString* Box = Drawing->Root.FindAttribute(FName("viewBox")))
        {
            FNumbers In{ *Box };
            std::ignore = In.Next(View.x) && In.Next(View.y) && In.Next(View.z) && In.Next(View.w);
        }
        if (View.z <= 0.0f || View.w <= 0.0f)
        {
            Given = FVector2(Given.x > 0.0f ? Given.x : kUsualSize.x, Given.y > 0.0f ? Given.y : kUsualSize.y);
            View = FVector4(0.0f, 0.0f, Given.x, Given.y);
        }
        const float Ratio = View.z / View.w;
        Drawing->Size = Given.x > 0.0f && Given.y > 0.0f ? Given : Given.x > 0.0f ? FVector2(Given.x, Given.x / Ratio)
            : Given.y > 0.0f ? FVector2(Given.y * Ratio, Given.y) : FVector2(View.z, View.w);
        Drawing->Painted = FUIDrawingPen(*Drawing, FUIntVector2(0u, 0u)).Measure();
        return Drawing;
    }

    FVector2 FUIDrawing::GetSize(bool bCropped) const
    {
        return bCropped ? Size * FVector2(Painted.z / View.z, Painted.w / View.w) : Size;
    }

    void FUIDrawing::Draw(FUIntVector2 Pixels, bool bCropped, TVector<uint8>& Out) const
    {
        FUIDrawingPen Pen(*this, Pixels);
        const FString* How = Root.FindAttribute(FName("preserveAspectRatio"));
        Pen.Paint(FUIDrawingPen::Fit(bCropped ? Painted : View, FVector2(float(Pixels.x), float(Pixels.y)), How ? How->View() : FStringView()));
        Out = std::move(Pen.Canvas);
    }
}
