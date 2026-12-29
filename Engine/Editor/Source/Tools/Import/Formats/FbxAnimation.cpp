#include "EditorPCH.h"
#include "FbxReader.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <tuple>

#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    using EShape = FCurveKey::EShape;
    using EMode  = FCurveEnd::EMode;

    namespace
    {
        // How far a handle reaches toward the next key when nothing says otherwise.
        constexpr float kThird = 0.333333f;

        enum EKeyFlags : uint32
        {
            Key_Constant         = 0x2,
            Key_Cubic            = 0x8,
            Key_ConstantNext     = 0x100,
            Key_Tcb              = 0x200,
            Key_User             = 0x400,
            Key_Clamp            = 0x1000,
            Key_TimeIndependent  = 0x2000,
            Key_ClampProgressive = 0x4000,
            Key_WeightedRight    = 0x1000000,
            Key_WeightedNextLeft = 0x2000000,
        };

        // A key and the two beside it, which is what a tangent the file leaves out is worked out from.
        struct FNeighbors
        {
            double Times[3];
            double Values[3];

            NODISCARD bool HasBefore() const { return Times[1] > Times[0]; }
            NODISCARD bool HasAfter() const { return Times[2] > Times[1]; }
            NODISCARD double SlopeBefore() const { return (Values[1] - Values[0]) / (Times[1] - Times[0]); }
            NODISCARD double SlopeAfter() const { return (Values[2] - Values[1]) / (Times[2] - Times[1]); }
        };

        // Bias past 500 percent bends the curve further than either neighbor asks for.
        double ExtremeBias(double Weight, bool bUp)
        {
            constexpr double kStart    = 5.0;
            constexpr double kStrength = 40.0;
            const double Excess = Weight - kStart;
            return Excess > 0.0 ? Excess * Excess * kStrength * (bUp ? 1.0 : -1.0) : 0.0;
        }

        float AutoSlope(const FNeighbors& Key, float LeftWeight, float RightWeight, double Bias, uint32 Flags)
        {
            if ((Flags & Key_Clamp) != 0 && (Key.Values[0] == Key.Values[1] || Key.Values[2] == Key.Values[1]))
            {
                return 0.0f;
            }

            double Slope = (Key.Values[2] - Key.Values[0]) / (Key.Times[2] - Key.Times[0]);
            if ((Flags & Key_TimeIndependent) == 0)
            {
                constexpr double kSmallestWeight = 0.0001;
                constexpr double kSmallestChange = 0.00001;
                const double Along  = (Key.Times[1] - Key.Times[0]) / (Key.Times[2] - Key.Times[0]);
                const double Weight = std::abs(Bias) / 100.0;
                Slope = Slope * 0.5 + (Key.SlopeBefore() * (1.0 - Along) + Key.SlopeAfter() * Along) * 0.5;
                if (Weight > kSmallestWeight)
                {
                    const double Target = Bias > 0.0 ? Key.SlopeAfter() : Key.SlopeBefore();
                    const double Change = Target - Slope;
                    Slope = Slope * (1.0 - Weight) + Target * Weight + ExtremeBias(Weight, (std::abs(Change) > kSmallestChange ? Change : Bias) > 0.0);
                }
            }

            if ((Flags & Key_ClampProgressive) != 0)
            {
                const double Sign  = Slope >= 0.0 ? 1.0 : -1.0;
                const double Left  = LeftWeight * (Key.Times[1] - Key.Times[0]);
                const double Right = RightWeight * (Key.Times[2] - Key.Times[1]);
                const double MostLeft  = Left > 0.0 ? Sign * (Key.Values[1] - Key.Values[0]) / Left : 0.0;
                const double MostRight = Right > 0.0 ? Sign * (Key.Values[2] - Key.Values[1]) / Right : 0.0;
                Slope = Sign * Math::Min(Sign * Slope, Math::Min(MostLeft > 0.0 ? MostLeft : 0.0, MostRight > 0.0 ? MostRight : 0.0));
            }
            return static_cast<float>(Slope);
        }

        // The first and last key only have a neighbor on one side.
        float AutoSlopeAtEnd(double Slope, double Bias, uint32 Flags)
        {
            if ((Flags & Key_ClampProgressive) != 0 || ((Flags & Key_Clamp) != 0 && Slope == 0.0))
            {
                return 0.0f;
            }
            return static_cast<float>((Flags & Key_TimeIndependent) == 0 ? Slope + ExtremeBias(std::abs(Bias) / 100.0, Bias > 0.0) : Slope);
        }

        // Slopes and reach of the handles from one key to the next. Those of the left handle belong to the key after it.
        struct FHandles
        {
            float Right      = 0.0f;
            float RightReach = kThird;
            float Left       = 0.0f;
            float LeftReach  = kThird;
        };

        // Adds keys in order, carrying over what a key says about the one after it.
        class FCurveWriter
        {
        public:

            explicit FCurveWriter(TVector<FCurveKey>& InKeys) : Keys(InKeys) {}

            void Add(double Time, double Value, double NextTime, EShape Shape, const FHandles& Next)
            {
                FCurveKey& Key = Keys.AddDefaultedGetRef();
                Key.Time  = Time;
                Key.Value = Value;
                Key.Shape = Shape;
                if (Time > PreviousTime)
                {
                    Key.LeftTime  = static_cast<float>(LeftReach * (Time - PreviousTime));
                    Key.LeftValue = Key.LeftTime * Left;
                }
                if (NextTime > Time)
                {
                    Key.RightTime  = static_cast<float>(Next.RightReach * (NextTime - Time));
                    Key.RightValue = Key.RightTime * Next.Right;
                }
                PreviousTime = Time;
                Left         = Next.Left;
                LeftReach    = Next.LeftReach;
            }

            float  Left         = 0.0f;
            float  LeftReach    = kThird;
            double PreviousTime = 0.0;

        private:

            TVector<FCurveKey>& Keys;
        };

        FHandles StraightTo(const FNeighbors& Key)
        {
            FHandles Handles;
            Handles.Right = Key.HasAfter() ? static_cast<float>(Key.SlopeAfter()) : 0.0f;
            Handles.Left  = Handles.Right;
            return Handles;
        }

        FCurveEnd ReadCurveEnd(const FFbxDocument& Document, int32 Curve, FStringView Name)
        {
            FCurveEnd End;
            const int32 Node = Document.Find(Curve, Name);
            const int32 Type = Document.Find(Node, "Type");
            if (Type == Constants::kIndexNone)
            {
                return End;
            }
            switch (Document.Integer(Type))
            {
            case 'A': End.Mode = EMode::RepeatOnward; break;
            case 'K': End.Mode = EMode::Slope; break;
            case 'M': End.Mode = EMode::RepeatMirrored; break;
            case 'R': End.Mode = EMode::Repeat; break;
            default: break;
            }
            const int32 Repetition = Document.Find(Node, "Repetition");
            End.Count = Repetition != Constants::kIndexNone ? Math::Max(static_cast<int32>(Document.Integer(Repetition)), Constants::kIndexNone) : End.Count;
            return End;
        }

        // Finds how far along a cubic from 0 to 1 its value is Target, with handles at First and Second.
        double SolveCubic(double First, double Second, double Target)
        {
            constexpr double kCloseEnough = 8.881784197001252e-16;
            const double C = First * 3.0;
            const double A = C - Second * 3.0 + 1.0;
            const double B = Second * 3.0 - C - C;
            double At   = Target;
            double Miss = 0.0;
            for (int32 Step = 1; Step <= 11; ++Step)
            {
                const double Square = At * At;
                Miss = A * (Square * At) + B * Square + C * At - Target;
                At  -= Miss / (3.0 * A * Square + 2.0 * B * At + C);
                if (Step >= 3 && Step % 2 == 1 && std::abs(Miss) <= kCloseEnough)
                {
                    break;
                }
            }
            return At;
        }
    }

    double FCurve::Evaluate(double Time, double Default, double TicksPerSecond, int32& Cursor) const
    {
        if (Keys.Num() <= 1)
        {
            return Keys.IsEmpty() ? Default : Keys[0].Value;
        }
        const bool bBeyond = Time < Keys[0].Time || Time > Keys.Last().Time;
        return bBeyond ? Beyond(Time, TicksPerSecond, Cursor) : Between(Time, Cursor);
    }

    double FCurve::Between(double Time, int32& Cursor) const
    {
        if (Cursor > 0 && Keys[Cursor - 1].Time > Time)
        {
            Cursor = 0;
        }
        while (Cursor < Keys.Num() && Keys[Cursor].Time <= Time)
        {
            ++Cursor;
        }
        if (Cursor == Keys.Num())
        {
            return Keys.Last().Value;
        }
        const FCurveKey& Next = Keys[Cursor];
        if (Cursor == 0)
        {
            return Next.Value;
        }
        const FCurveKey& Key = Keys[Cursor - 1];
        if (Key.Time == Time || Key.Shape == EShape::Hold)
        {
            return Key.Value;
        }
        if (Key.Shape == EShape::HoldNext)
        {
            return Next.Value;
        }

        const double PerSecond = 1.0 / (Next.Time - Key.Time);
        double Along = (Time - Key.Time) * PerSecond;
        if (Key.Shape == EShape::Linear)
        {
            return Key.Value * (1.0 - Along) + Next.Value * Along;
        }
        Along = SolveCubic(Key.RightTime * PerSecond, 1.0 - Next.LeftTime * PerSecond, Along);
        const double Back   = 1.0 - Along;
        const double First  = Key.Value + Key.RightValue;
        const double Second = Next.Value - Next.LeftValue;
        return Back * Back * Back * Key.Value + 3.0 * (Back * Back * Along * First + Back * (Along * Along) * Second) + Along * Along * Along * Next.Value;
    }

    // Repeats go by whole ticks, so that a loop lands on the same keys every time around.
    double FCurve::Beyond(double Time, double TicksPerSecond, int32& Cursor) const
    {
        const bool       bBefore = Time < Keys[0].Time;
        const FCurveKey& Key     = bBefore ? Keys[0] : Keys.Last();
        const FCurveEnd& End     = bBefore ? Before : After;
        if (End.Mode == EMode::Slope)
        {
            const float Reach = bBefore ? Key.RightTime : Key.LeftTime;
            const float Rise  = bBefore ? Key.RightValue : Key.LeftValue;
            return Key.Value + Rise * ((Time - Key.Time) / Reach);
        }

        const double First    = std::rint(Keys[0].Time * TicksPerSecond);
        const double Last     = std::rint(Keys.Last().Time * TicksPerSecond);
        const double Duration = Last - First;
        if (End.Mode == EMode::Hold || End.Count == 0 || !(Duration >= 1.0))
        {
            return Key.Value;
        }

        const double Ticks = Time * TicksPerSecond;
        const double Past  = bBefore ? First - Ticks : Ticks - Last;
        double Round = std::floor(Past / Duration);
        double Into  = Past - Round * Duration;
        if (End.Count > 0 && Round >= End.Count)
        {
            Round = End.Count - 1;
            Into  = Duration;
        }
        const bool bBackward = End.Mode == EMode::RepeatMirrored && std::fmod(Round, 2.0) == 0.0;
        Into = bBackward != bBefore ? Duration - Into : Into;

        const double Value = Between((First + Into) / TicksPerSecond, Cursor);
        const double Rise  = Keys.Last().Value - Keys[0].Value;
        return End.Mode == EMode::RepeatOnward ? Value + (bBefore ? -Rise : Rise) * (Round + 1.0) : Value;
    }

    bool FFbxReader::ReadCurves()
    {
        TVector<int32> Sources(Curves.Num());
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Curve)
            {
                Sources[ItemOf(Object)] = Objects[Object].Source;
            }
        }

        constexpr uint32 kWorthSharing = 64;
        std::atomic<bool> bIntact = true;
        Jobs::ParallelFor(static_cast<uint32>(Curves.Num()), [&](uint32 i)
        {
            Curves[i].Before = ReadCurveEnd(Document, Sources[i], "Pre-Extrapolation");
            Curves[i].After  = ReadCurveEnd(Document, Sources[i], "Post-Extrapolation");
            if (!(Document.Version() < FFbxObjects::kFirstWithIds ? ReadTakeCurve(Sources[i], Curves[i]) : ReadCurve(Sources[i], Curves[i])))
            {
                bIntact = false;
            }
        }, kWorthSharing);
        return bIntact || Fail("an animation curve is damaged.");
    }

    bool FFbxReader::ReadCurveArrays(int32 Source, FCurveArrays& Arrays) const
    {
        // From this version on, texts write the bits of these numbers as whole ones.
        constexpr int32 kFirstWithBits = 7200;
        const bool bBits = !Document.IsBinary() && Document.Version() >= kFirstWithBits;
        for (const int32 Node : Document.Children(Source))
        {
            const FStringView Name = Document.Name(Node);
            const bool bIntact = Name == "KeyTime"          ? Document.Read(Node, Arrays.Times)
                               : Name == "KeyValueFloat"    ? Document.Read(Node, Arrays.Values)
                               : Name == "KeyAttrFlags"     ? Document.Read(Node, Arrays.Flags)
                               : Name == "KeyAttrRefCount"  ? Document.Read(Node, Arrays.Repeats)
                               : Name != "KeyAttrDataFloat" || (bBits ? Document.Read(Node, Arrays.DataBits) : Document.Read(Node, Arrays.Data));
            if (!bIntact)
            {
                return false;
            }
        }
        return true;
    }

    bool FFbxReader::ReadCurve(int32 Source, FCurve& Curve) const
    {
        FCurveArrays Arrays;
        if (!ReadCurveArrays(Source, Arrays))
        {
            return false;
        }
        constexpr int32 kDataPerKey = 4;
        const int32 Count  = Arrays.Times.Num();
        const int32 Groups = Arrays.Repeats.Num();
        const bool  bBits  = !Arrays.DataBits.IsEmpty();
        if (Arrays.Values.Num() != Count || Arrays.Flags.Num() != Groups || (bBits ? Arrays.DataBits.Num() : Arrays.Data.Num()) != Groups * kDataPerKey)
        {
            return false;
        }

        // Keys in a row that share their settings are stored as one group.
        const auto DataOf = [&](int32 Group, int32 Which)
        {
            const int32 At = Group * kDataPerKey + Which;
            return bBits ? std::bit_cast<float>(Arrays.DataBits[At]) : Arrays.Data[At];
        };
        const auto TimeOf = [&](int32 Key) { return static_cast<double>(Arrays.Times[Key]) / TicksPerSecond; };

        FCurveWriter Writer(Curve.Keys);
        Curve.Keys.Reserve(Count);
        int32 Group = 0;
        int32 Left  = Groups > 0 ? Arrays.Repeats[0] : 0;
        for (int32 i = 0; i < Count; ++i)
        {
            if (Left <= 0)
            {
                return false;
            }
            const double Time  = TimeOf(i);
            const double Value = Arrays.Values[i];
            const FNeighbors Key =
            {
                { i > 0 ? Writer.PreviousTime : Time, Time, i + 1 < Count ? TimeOf(i + 1) : Time },
                { i > 0 ? Arrays.Values[i - 1] : Value, Value, i + 1 < Count ? Arrays.Values[i + 1] : Value },
            };

            const uint32 Flags = static_cast<uint32>(Arrays.Flags[Group]);
            EShape   Shape = EShape::Linear;
            FHandles Handles;
            if ((Flags & Key_Constant) != 0)
            {
                Shape = (Flags & Key_ConstantNext) != 0 ? EShape::HoldNext : EShape::Hold;
            }
            else if ((Flags & Key_Cubic) == 0)
            {
                Handles = StraightTo(Key);
            }
            else
            {
                constexpr float kWeightUnit = 0.0001f;
                const uint32 Reaches = std::bit_cast<uint32>(DataOf(Group, 2));
                Shape = EShape::Cubic;
                Handles.Right      = DataOf(Group, 0);
                Handles.Left       = DataOf(Group, 1);
                Handles.RightReach = (Flags & Key_WeightedRight) != 0 ? static_cast<float>(Reaches & 0xffff) * kWeightUnit : kThird;
                Handles.LeftReach  = (Flags & Key_WeightedNextLeft) != 0 ? static_cast<float>(Reaches >> 16) * kWeightUnit : kThird;
                if ((Flags & Key_Tcb) != 0)
                {
                    const double Tension    = DataOf(Group, 0);
                    const double Continuity = DataOf(Group, 1);
                    const double Bias       = DataOf(Group, 2);
                    const double Before     = Key.HasBefore() ? Key.SlopeBefore() : 0.0;
                    const double After      = Key.HasAfter() ? Key.SlopeAfter() : 0.0;
                    const double Share      = (Key.HasBefore() && Key.HasAfter() ? 0.5 : 1.0) * (1.0 - Tension);
                    Writer.Left       = static_cast<float>(Share * (1.0 + Bias) * (1.0 - Continuity) * Before + Share * (1.0 - Bias) * (1.0 + Continuity) * After);
                    Handles.Right     = static_cast<float>(Share * (1.0 + Bias) * (1.0 + Continuity) * Before + Share * (1.0 - Bias) * (1.0 - Continuity) * After);
                    Handles.Left      = 0.0f;
                    Handles.LeftReach = kThird;
                }
                else if ((Flags & Key_User) == 0)
                {
                    constexpr float kSameBias = 0.0001f;
                    const double LeftBias  = -Writer.Left;
                    const double RightBias = Handles.Right;
                    if (Key.HasBefore() && Key.HasAfter())
                    {
                        const bool bSame = std::abs(Writer.Left + Handles.Right) <= kSameBias;
                        const float Right = AutoSlope(Key, Writer.LeftReach, Handles.RightReach, RightBias, Flags);
                        Writer.Left   = bSame ? Right : AutoSlope(Key, Writer.LeftReach, Handles.RightReach, LeftBias, Flags);
                        Handles.Right = Right;
                    }
                    else
                    {
                        Handles.Right = Key.HasBefore() ? AutoSlopeAtEnd(Key.SlopeBefore(), LeftBias, Flags)
                                      : Key.HasAfter()  ? AutoSlopeAtEnd(Key.SlopeAfter(), RightBias, Flags) : 0.0f;
                        Writer.Left   = Handles.Right;
                    }
                }
            }
            Writer.Add(Time, Value, Key.Times[2], Shape, Handles);

            if (--Left == 0 && ++Group < Groups)
            {
                Left = Arrays.Repeats[Group];
            }
        }
        return true;
    }

    // The keys of a take are one list, where a letter after the time and value of each says what else follows.
    bool FFbxReader::ReadTakeCurve(int32 Source, FCurve& Curve) const
    {
        const int32 List = Document.Find(Source, "Key");
        if (List == Constants::kIndexNone)
        {
            return true;
        }
        constexpr int64 kOldestVersion = 4003;
        constexpr int64 kLatestVersion = 4005;
        TVector<double> Data;
        const int32 CountNode = Document.Find(Source, "KeyCount");
        if (CountNode == Constants::kIndexNone || !Document.Read(List, Data))
        {
            return false;
        }
        const int64 Given   = Document.Integer(Document.Find(Source, "KeyVer"));
        const int64 Version = Given > 0 ? Given : kLatestVersion;
        const int64 Count   = Document.Integer(CountNode);

        int32 At = 0;
        const auto Has  = [&](int32 Numbers) { return Data.Num() - At >= Numbers; };
        const auto Next = [&] { return Has(1) ? Data[At++] : 0.0; };

        FCurveWriter Writer(Curve.Keys);
        for (int64 i = 0; i < Count; ++i)
        {
            if (!Has(3))
            {
                return false;
            }
            const double Time  = Next() / TicksPerSecond;
            const double Value = Next();
            const char   Kind  = static_cast<char>(Next());
            EShape   Shape = EShape::Linear;
            FHandles Handles;
            bool     bAuto = false;
            if (Kind == 'U')
            {
                Shape = EShape::Cubic;
                const char Mode = static_cast<char>(Next());
                int32 Reaches = 1;
                bAuto = Mode != 's' && Mode != 'b';
                switch (Mode)
                {
                case 's':
                case 'b':
                    Handles.Right = static_cast<float>(Next());
                    Handles.Left  = static_cast<float>(Next());
                    Reaches = Version == kOldestVersion ? 0 : 1;
                    break;
                case 'a':
                    Reaches = Version < kLatestVersion ? 0 : 1;
                    break;
                case 'p':
                case 'q':
                    At += 2;
                    Reaches = Version < kLatestVersion ? 1 : 2;
                    break;
                case 't':
                    At += 3;
                    Reaches = 0;
                    break;
                case 'd':
                    At += 1;
                    break;
                default:
                    return false;
                }
                for (; Reaches > 0; --Reaches)
                {
                    const char Which = static_cast<char>(Next());
                    if (Which != 'n' && Which != 'a' && Which != 'l' && Which != 'r' && Which != 'c')
                    {
                        return false;
                    }
                    Handles.RightReach = Which == 'a' || Which == 'r' ? static_cast<float>(Next()) : Handles.RightReach;
                    Handles.LeftReach  = Which == 'a' || Which == 'l' ? static_cast<float>(Next()) : Handles.LeftReach;
                }
            }
            else if (Kind == 'C')
            {
                Shape = Version > kOldestVersion && static_cast<char>(Next()) == 'n' ? EShape::HoldNext : EShape::Hold;
            }
            else if (Kind != 'L')
            {
                return false;
            }

            const bool bLast = i + 1 >= Count;
            if (!bLast && !Has(2))
            {
                return false;
            }
            const FNeighbors Key =
            {
                { Writer.PreviousTime, Time, bLast ? Time : Data[At] / TicksPerSecond },
                { i > 0 ? Curve.Keys.Last().Value : Value, Value, bLast ? Value : Data[At + 1] },
            };
            if (bAuto)
            {
                Handles.Right = i > 0 ? AutoSlope(Key, Writer.LeftReach, Handles.RightReach, 0.0, Key_ClampProgressive | Key_TimeIndependent) : 0.0f;
                Writer.Left   = Handles.Right;
            }
            else if (Shape == EShape::Linear)
            {
                Handles = StraightTo(Key);
            }
            Writer.Add(Time, Value, Key.Times[2], Shape, Handles);
        }
        return At == Data.Num();
    }

    void FFbxReader::ReadAnimatedValues()
    {
        constexpr FStringView kAxes[3]      = { "X", "Y", "Z" };
        constexpr FStringView kLongAxes[3]  = { "d|X", "d|Y", "d|Z" };
        constexpr uint32 kWorthSharing = 256;
        Jobs::ParallelFor(static_cast<uint32>(Objects.Num()), [&](uint32 Index)
        {
            const int32 Object = static_cast<int32>(Index);
            if (Objects[Object].Kind != EKind::AnimatedValue)
            {
                return;
            }
            FAnimatedValue& Value = AnimatedValues[ItemOf(Object)];
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                Value.Default[Axis] = Objects.Real(Object, kLongAxes[Axis], Objects.Real(Object, kAxes[Axis], 0.0));
            }

            int32 Part = 0;
            Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Link)
            {
                if (Objects[Link.From].Kind != EKind::Curve || !Link.FromProperty.IsEmpty())
                {
                    return;
                }
                const auto  IsAxis = [&](int32 Axis) { return Link.ToProperty == kAxes[Axis] || Link.ToProperty == kLongAxes[Axis]; };
                const int32 Axis   = IsAxis(1) ? 1 : IsAxis(2) ? 2 : 0;
                Value.Curves[Axis] = ItemOf(Link.From);
                if (Document.Version() < FFbxObjects::kFirstWithIds)
                {
                    const int32 Default = Document.Find(Objects[Link.From].Source, "Default");
                    Value.Default[Part] = Document.Real(Default, 0, Value.Default[Part]);
                    ++Part;
                }
                else
                {
                    Value.Default[Axis] = Objects.Real(Object, Link.ToProperty, Value.Default[Axis]);
                }
            });
        }, kWorthSharing);
    }

    // Samples the curves of one clip into keys for the transform of every node it moves.
    class FFbxReader::FClipBaker
    {
    public:

        FClipBaker(const FFbxReader& InReader, int32 Clip)
            : Reader(InReader)
            , Range(InReader.FindClipRange(Clip))
        {
            Reader.Objects.ForEachInto(Clip, [&](const FFbxObjects::FLink& Link)
            {
                if (Link.FromProperty.IsEmpty() && Link.ToProperty.IsEmpty() && Reader.Objects[Link.From].Kind == EKind::Layer)
                {
                    AddLayer(Link.From);
                }
            });
            Algo::StableSort(Moves, [](const FMove& A, const FMove& B) { return A.Node < B.Node; });
            Algo::StableSort(BlendMoves, [](const FBlendMove& A, const FBlendMove& B) { return A.Channel < B.Channel; });
        }

        // Finds out which nodes move, and gives each a track to bake.
        void Prepare(FFbxFile::FClip& Clip)
        {
            Clip.Duration = Range.x < Range.y ? Range.y - Range.x : 0.0;
            Playback      = Clip.Duration > 0.0 ? Range : FDVector2(0.0);

            TVector<FSampleTime> Times;
            for (const FLayer& Layer : Layers)
            {
                if (Layer.WeightValue != Constants::kIndexNone)
                {
                    AddTimes(Times, Reader.AnimatedValues[Layer.WeightValue], true, Time_Plain);
                }
            }
            if (!Times.IsEmpty())
            {
                Finish(Times);
                WeightTimes = Move(Times);
            }

            const int32 NodeCount = Reader.NodeSources.Num();
            TVector<bool> bMoves(NodeCount, false);
            for (const FMove& Moved : Moves)
            {
                bMoves[Moved.Node] = true;
            }
            HelperScales.SetNum(NodeCount);
            for (int32 Node = 0; Node < NodeCount; ++Node)
            {
                if (bMoves[Node] && Reader.NodeSources[Node].bScaleHelper)
                {
                    MarkBesideHelper(Node, bMoves);
                }
            }

            for (int32 Node = 0; Node < NodeCount; ++Node)
            {
                if (bMoves[Node])
                {
                    Clip.Tracks.AddDefaultedGetRef().Node = Node;
                    // In order and before any track, as other nodes take the scale of a helper into account.
                    if (Reader.NodeSources[Node].bScaleHelper)
                    {
                        SampleScale(Node, HelperScales[Node]);
                    }
                }
            }
        }

        void BakeBlends(FFbxFile::FClip& Clip) const
        {
            FSamples<double> Percents;
            for (int32 First = 0, Next = 0; First < BlendMoves.Num(); First = Next)
            {
                const int32 Channel = BlendMoves[First].Channel;
                Percents.Times.Reset();
                Percents.Values.Reset();
                for (Next = First; Next < BlendMoves.Num() && BlendMoves[Next].Channel == Channel; ++Next)
                {
                    AddTimes(Percents.Times, Reader.AnimatedValues[BlendMoves[Next].Value], Layers.Num() > 1, Time_Key);
                }
                Finish(Percents.Times);

                for (const FSampleTime& Time : Percents.Times)
                {
                    double Percent = Reader.File.BlendChannels[Channel].Percent;
                    for (int32 i = First; i < Next; ++i)
                    {
                        int32        Cursors[3] = {};
                        const double Value = Evaluate(Reader.AnimatedValues[BlendMoves[i].Value], Time.At(), Cursors).x;
                        const FLayer& Layer = Layers[BlendMoves[i].Layer];
                        const double Weight = BlendMoves[i].Layer == 0 || !Layer.bBlended ? 1.0 : WeightOf(Layer, Time.At());
                        const bool   bAdds  = BlendMoves[i].Layer != 0 && Layer.bAdditive;
                        Percent = (bAdds ? Percent : Percent * (1.0 - Weight)) + Value * Weight;
                    }
                    Percents.Values.Add(Percent);
                }

                FFbxFile::FBlendTrack& Track = Clip.BlendTracks.AddDefaultedGetRef();
                Track.Channel = Channel;
                Store(Percents, Track.Percent);
            }
        }

        void Bake(FFbxFile::FTrack& Track) const
        {
            FSamples<FDVector3>   Vectors;
            FSamples<FDoubleQuat> Rotations;
            SampleTranslation(Track.Node, Vectors);
            Store(Vectors, Track.Translation);
            SampleRotation(Track.Node, Rotations);
            Store(Rotations, Track.Rotation);
            if (Reader.NodeSources[Track.Node].bScaleHelper)
            {
                Store(HelperScales[Track.Node], Track.Scale);
            }
            else
            {
                SampleScale(Track.Node, Vectors);
                Store(Vectors, Track.Scale);
            }
        }

    private:

        static constexpr double kRate          = 30.0;
        // Keys closer together than this are not worth any between them.
        static constexpr double kShortestGap   = 1.0 / 19.5;
        static constexpr int32  kMostPerGap    = 32;

        enum ETimeFlags : uint32
        {
            Time_Plain     = 0,
            // Right before or right after the time, where the value jumps.
            Time_Before    = 1,
            Time_After     = 2,
            Time_Jump      = Time_Before | Time_After,
            // There is a sample at the very time of the jump as well.
            Time_WithJump  = 4,
            Time_Key       = 8,
        };

        struct FSampleTime
        {
            double Time;
            uint32 Flags;

            NODISCARD uint32 Side() const { return (Flags & Time_Jump) ^ Time_Before; }
            NODISCARD double At() const { return (Flags & Time_Jump) == 0 ? Time : std::nextafter(Time, (Flags & Time_Before) != 0 ? -static_cast<double>(INFINITY) : static_cast<double>(INFINITY)); }
        };

        template <typename T>
        struct FSamples
        {
            TVector<FSampleTime> Times;
            TVector<T>           Values;
        };

        struct FLayer
        {
            bool   bBlended         = true;
            bool   bAdditive        = true;
            bool   bComposeRotation = true;
            bool   bComposeScale    = true;
            double Weight           = 1.0;
            int32  WeightValue      = Constants::kIndexNone;
        };

        // A property of a node that a layer moves.
        struct FMove
        {
            int32         Node;
            int32         Layer;
            ENodeProperty Property;
            int32         Value;
        };

        struct FBlendMove
        {
            int32 Channel;
            int32 Layer;
            int32 Value;
        };

        struct FActiveMove
        {
            const FMove* Move;
            bool         bRepeated;
            int32        Cursors[3] = {};
        };

        using FActiveMoves = TInlineVector<FActiveMove, 8>;

        static double AsWeight(double Percent)
        {
            constexpr double kFull = 0.99999;
            const double Weight = Math::Max(Percent / 100.0, 0.0);
            return Weight > kFull ? 1.0 : Weight;
        }

        void AddLayer(int32 Object)
        {
            enum class EBlend : int64 { Additive, Override, Passthrough };
            const FFbxObjects& Objects = Reader.Objects;
            const int64 Blend = Objects.Integer(Object, "BlendMode", 0);
            const int32 Index = Layers.Num();
            FLayer& Layer = Layers.AddDefaultedGetRef();
            Layer.bAdditive        = Blend == static_cast<int64>(EBlend::Additive);
            Layer.bBlended         = Layer.bAdditive || Blend == static_cast<int64>(EBlend::Passthrough);
            Layer.bComposeRotation = Objects.Integer(Object, "RotationAccumulationMode", 0) == 0;
            Layer.bComposeScale    = Objects.Integer(Object, "ScaleAccumulationMode", 0) == 0;
            Layer.Weight           = AsWeight(Objects.Real(Object, "Weight", 100.0));

            Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Held)
            {
                if (!Held.FromProperty.IsEmpty() || !Held.ToProperty.IsEmpty() || Objects[Held.From].Kind != EKind::AnimatedValue)
                {
                    return;
                }
                const int32 Value = Reader.Items[Held.From];
                Objects.ForEachFrom(Held.From, [&](const FFbxObjects::FLink& Target)
                {
                    if (!Target.ToProperty.IsEmpty() && Objects[Target.To].Kind == EKind::Node)
                    {
                        Moves.Add({ Reader.Items[Target.To], Index, FindNodeProperty(Target.ToProperty), Value });
                    }
                    else if (Target.ToProperty == "DeformPercent" && Objects[Target.To].Kind == EKind::BlendChannel)
                    {
                        BlendMoves.Add({ Reader.Items[Target.To], Index, Value });
                    }
                    else if (Target.To == Object && Target.ToProperty == "Weight")
                    {
                        Layer.WeightValue = Value;
                    }
                });
            });
        }

        // The nodes beside a scale helper move with it, and so do the helpers that take on its scale.
        void MarkBesideHelper(int32 Helper, TVector<bool>& bMoves) const
        {
            const FFbxFile::FNode& Parent = Reader.File.Nodes[Reader.NodeSources[Helper].Parent];
            for (int32 Node = Parent.FirstChild; Node < Parent.FirstChild + Parent.ChildCount; ++Node)
            {
                const FNodeSource& Source = Reader.NodeSources[Node];
                const int32 Taken = Source.ScaleSource != Constants::kIndexNone ? Reader.NodeSources[Source.ScaleSource].ScaleHelper : Constants::kIndexNone;
                bMoves[Node] = true;
                if (Node != Helper && Taken != Constants::kIndexNone && Source.ScaleHelper != Constants::kIndexNone && bMoves[Taken])
                {
                    bMoves[Source.ScaleHelper] = true;
                }
            }
        }

        static void AddTimes(TVector<FSampleTime>& Times, const FCurve& Curve, bool bResampleLinear, uint32 KeyFlag)
        {
            for (int32 i = 0; i < Curve.Keys.Num(); ++i)
            {
                const FCurveKey& Key = Curve.Keys[i];
                Times.Add({ Key.Time, KeyFlag });
                if (i + 1 == Curve.Keys.Num())
                {
                    break;
                }
                const FCurveKey& Next = Curve.Keys[i + 1];
                const double     Gap  = Next.Time - Key.Time;
                if (Key.Value == Next.Value && Key.RightValue == 0.0f && Next.LeftValue == 0.0f)
                {
                    continue;
                }
                if (Key.Shape == EShape::Hold || Key.Shape == EShape::HoldNext)
                {
                    Times.Add(Key.Shape == EShape::Hold ? FSampleTime{ Next.Time, Time_Before } : FSampleTime{ Key.Time, Time_After });
                }
                else if ((bResampleLinear || Key.Shape == EShape::Cubic) && Gap > kShortestGap)
                {
                    constexpr double kHalfFrame = 0.5 / kRate;
                    double Stride = 1.0;
                    while (Gap * kRate / Stride >= kMostPerGap)
                    {
                        Stride *= 2.0;
                    }
                    const double First = std::ceil((Key.Time + kHalfFrame) * kRate / Stride) * Stride;
                    for (int32 Step = 0; Step < kMostPerGap; ++Step)
                    {
                        const double Time = (First + Step * Stride) / kRate;
                        if (Time >= Next.Time - kHalfFrame)
                        {
                            break;
                        }
                        Times.Add({ Time, Time_Plain });
                    }
                }
            }
        }

        void AddTimes(TVector<FSampleTime>& Times, const FAnimatedValue& Value, bool bResampleLinear, uint32 KeyFlag) const
        {
            for (const int32 Curve : Value.Curves)
            {
                if (Curve != Constants::kIndexNone)
                {
                    AddTimes(Times, Reader.Curves[Curve], bResampleLinear, KeyFlag);
                }
            }
        }

        void Finish(TVector<FSampleTime>& Times) const
        {
            Times.Append(WeightTimes);
            if (Times.IsEmpty())
            {
                Times.Add({ Playback.x, Time_Plain });
                Times.Add({ Playback.y, Time_Plain });
            }
            Algo::StableSort(Times, [](const FSampleTime& A, const FSampleTime& B) { return A.Time != B.Time ? A.Time < B.Time : A.Side() < B.Side(); });

            int32 Kept = 0;
            for (int32 i = 1; i < Times.Num(); ++i)
            {
                FSampleTime& Last = Times[Kept];
                FSampleTime  Next = Times[i];
                if (Next.Time == Last.Time)
                {
                    if (Next.Side() == Last.Side())
                    {
                        Last.Flags |= Next.Flags;
                        continue;
                    }
                    Next.Flags |= (Last.Flags & Time_Before) != 0 ? Time_WithJump : 0;
                    Last.Flags |= (Last.Flags & Time_Before) == 0 && (Next.Flags & Time_After) != 0 ? Time_WithJump : 0;
                }
                Times[++Kept] = Next;
            }
            Times.SetNum(Kept + 1);

            constexpr double kTooClose = 0.25 / kRate;
            Kept = 0;
            for (int32 i = 0; i < Times.Num(); ++i)
            {
                const FSampleTime Time = Times[i];
                const bool bClose = (Kept > 0 && Time.Time - Times[Kept - 1].Time < kTooClose) || (i + 1 < Times.Num() && Times[i + 1].Time - Time.Time < kTooClose);
                if (Time.Flags != Time_Plain || !bClose)
                {
                    Times[Kept++] = Time;
                }
            }
            Times.SetNum(Kept);
        }

        NODISCARD TSpan<const FMove> MovesOf(int32 Node) const
        {
            const auto First = Algo::LowerBound(Moves, Node, [](const FMove& Move, int32 Wanted) { return Move.Node < Wanted; });
            int32 Count = 0;
            while (First + Count != Moves.end() && First[Count].Node == Node)
            {
                ++Count;
            }
            return Count > 0 ? TSpan<const FMove>(&*First, Count) : TSpan<const FMove>();
        }

        template <typename TPred>
        FActiveMoves Pick(int32 Node, TPred&& Wants) const
        {
            FActiveMoves Active;
            for (const FMove& Move : MovesOf(Node))
            {
                if (Wants(Move.Property))
                {
                    const bool bRepeated = Algo::AnyOf(Active, [&](const FActiveMove& Other) { return Other.Move->Layer == Move.Layer && Other.Move->Property == Move.Property; });
                    Active.Add({ &Move, bRepeated });
                }
            }
            return Active;
        }

        NODISCARD FDVector3 Evaluate(const FAnimatedValue& Value, double Time, int32 (&Cursors)[3]) const
        {
            FDVector3 Result = Value.Default;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                if (Value.Curves[Axis] != Constants::kIndexNone)
                {
                    Result[Axis] = Reader.Curves[Value.Curves[Axis]].Evaluate(Time, Result[Axis], Reader.TicksPerSecond, Cursors[Axis]);
                }
            }
            return Result;
        }

        void Apply(FNodeProperties& Properties, FActiveMoves& Active, double Time) const
        {
            for (FActiveMove& Each : Active)
            {
                if (Each.bRepeated)
                {
                    continue;
                }
                const FMove&    Move  = *Each.Move;
                const FDVector3 Value = Evaluate(Reader.AnimatedValues[Move.Value], Time, Each.Cursors);
                if (Move.Layer == 0)
                {
                    Properties[Move.Property] = Value;
                }
                else
                {
                    Blend(Properties, Move, Value, Time);
                }
            }
        }

        static double Power(double Value, double Exponent)
        {
            return Exponent <= 0.0 ? 1.0 : Exponent >= 1.0 ? Value : std::copysign(std::pow(std::abs(Value), Exponent), Value);
        }

        NODISCARD double WeightOf(const FLayer& Layer, double Time) const
        {
            if (Layer.WeightValue == Constants::kIndexNone)
            {
                return Layer.Weight;
            }
            int32 Cursors[3] = {};
            return AsWeight(Evaluate(Reader.AnimatedValues[Layer.WeightValue], Time, Cursors).x);
        }

        void Blend(FNodeProperties& Properties, const FMove& Move, const FDVector3& Value, double Time) const
        {
            const FLayer& Layer  = Layers[Move.Layer];
            FDVector3&    Result = Properties[Move.Property];
            if (!Layer.bBlended)
            {
                Result = Value;
                return;
            }
            const double Weight = WeightOf(Layer, Time);

            if (Move.Property == ENodeProperty::Scaling && Layer.bComposeScale)
            {
                for (int32 Axis = 0; Axis < 3; ++Axis)
                {
                    Result[Axis] = (Layer.bAdditive ? Result[Axis] : Power(Result[Axis], 1.0 - Weight)) * Power(Value[Axis], Weight);
                }
            }
            else if (Move.Property == ENodeProperty::Rotation && Layer.bComposeRotation)
            {
                const int32       Order = Properties.RotationOrder();
                const FDoubleQuat From  = EulerToQuat(Result, Order);
                const FDoubleQuat To    = EulerToQuat(Value, Order);
                Result = QuatToEuler(Layer.bAdditive ? From * Slerp(FDoubleQuat(1.0, 0.0, 0.0, 0.0), To, Weight) : Slerp(From, To, Weight), Order);
            }
            else
            {
                Result = (Layer.bAdditive ? Result : Result * (1.0 - Weight)) + Value * Weight;
            }
        }

        static FDoubleQuat Slerp(const FDoubleQuat& From, FDoubleQuat To, double Along)
        {
            double Cosine = Math::Dot(From, To);
            if (Cosine < 0.0)
            {
                Cosine = -Cosine;
                To     = -To;
            }
            const double Angle = std::acos(Math::Clamp(Cosine, 0.0, 1.0));
            if (Angle <= static_cast<double>(TNumericLimits<float>::Min()))
            {
                return From;
            }
            return Math::Normalize(From * (std::sin((1.0 - Along) * Angle) / std::sin(Angle)) + To * (std::sin(Along * Angle) / std::sin(Angle)));
        }

        // What a node's translation or scale is multiplied by at each time, from the helper of the node it takes its scale from.
        class FInheritedScale
        {
        public:

            FInheritedScale(const FClipBaker& Baker, int32 Owner)
            {
                const int32 Helper = Owner != Constants::kIndexNone ? Baker.Reader.NodeSources[Owner].ScaleHelper : Constants::kIndexNone;
                if (Helper != Constants::kIndexNone)
                {
                    Constant = Baker.Reader.File.Nodes[Helper].Local.Scale;
                    Keys     = !Baker.HelperScales[Helper].Times.IsEmpty() ? &Baker.HelperScales[Helper] : nullptr;
                }
            }

            NODISCARD bool IsMoving() const
            {
                return Keys != nullptr && Algo::AnyOf(Keys->Values, [this](const FDVector3& Scale) { return Scale != Keys->Values[0]; });
            }

            void AddTimes(TVector<FSampleTime>& Times) const
            {
                if (Keys != nullptr)
                {
                    for (const FSampleTime& Time : Keys->Times)
                    {
                        Times.Add({ Time.Time, Time.Flags & (Time_Jump | Time_WithJump) });
                    }
                }
            }

            NODISCARD FDVector3 At(double Time)
            {
                if (Keys == nullptr)
                {
                    return Constant;
                }
                const TVector<FSampleTime>& Times = Keys->Times;
                while (Cursor < Times.Num() && Times[Cursor].At() <= Time)
                {
                    ++Cursor;
                }
                if (Cursor == 0 || Cursor == Times.Num())
                {
                    return Keys->Values[Math::Max(Cursor - 1, 0)];
                }
                const double First = Times[Cursor - 1].At();
                const double Along = (Time - First) / (Times[Cursor].At() - First);
                return Keys->Values[Cursor - 1] * (1.0 - Along) + Keys->Values[Cursor] * Along;
            }

        private:

            FDVector3                  Constant = FDVector3(1.0);
            const FSamples<FDVector3>* Keys     = nullptr;
            int32                      Cursor   = 0;
        };

        // Calls AtTime for the properties of a node at each time that its chosen moves need.
        template <typename T, typename TVisitor>
        void Sample(int32 Node, FActiveMoves& Active, FSamples<T>& Out, TVisitor&& AtTime) const
        {
            Finish(Out.Times);
            Out.Values.Reset();
            Out.Values.Reserve(Out.Times.Num());
            FNodeProperties Properties = Reader.NodeSources[Node].Properties;
            const FNodeProperties Still = Properties;
            const bool bLayered = Algo::AnyOf(Active, [](const FActiveMove& Each) { return Each.Move->Layer > 0; });
            for (const FSampleTime& Time : Out.Times)
            {
                if (bLayered)
                {
                    Properties = Still;
                }
                Apply(Properties, Active, Time.At());
                Out.Values.Add(AtTime(Properties, Time.At()));
            }
        }

        void SampleTranslation(int32 Node, FSamples<FDVector3>& Out) const
        {
            const FNodeSource& Source = Reader.NodeSources[Node];
            const auto IsPivot = [](ENodeProperty Property) { return Property >= ENodeProperty::RotationOffset && Property <= ENodeProperty::ScalingPivot; };
            const bool bPivots = Source.Properties.HasPivots() || Algo::AnyOf(MovesOf(Node), [&](const FMove& Move) { return IsPivot(Move.Property); });
            FActiveMoves Active = Pick(Node, [&](ENodeProperty Property) { return bPivots ? Property <= ENodeProperty::RotationOrder : Property == ENodeProperty::Translation; });

            FInheritedScale Scale(*this, !Source.bScaleHelper ? Source.Parent : Constants::kIndexNone);
            const bool bMovingScale = Scale.IsMoving();
            Out.Times.Reset();
            Scale.AddTimes(Out.Times);
            for (const FActiveMove& Each : Active)
            {
                const bool bOwn = Each.Move->Property == ENodeProperty::Translation;
                AddTimes(Out.Times, Reader.AnimatedValues[Each.Move->Value], bMovingScale || !bOwn, bOwn ? Time_Key : Time_Plain);
            }
            Sample(Node, Active, Out, [&](const FNodeProperties& Properties, double Time) { return Properties.Translation(FDVector3(1.0)) * Scale.At(Time); });
        }

        void SampleRotation(int32 Node, FSamples<FDoubleQuat>& Out) const
        {
            FActiveMoves Active = Pick(Node, [](ENodeProperty Property)
            {
                return Property == ENodeProperty::Rotation || Property == ENodeProperty::PreRotation || Property == ENodeProperty::PostRotation || Property == ENodeProperty::RotationOrder;
            });
            Out.Times.Reset();
            for (const FActiveMove& Each : Active)
            {
                AddTimes(Out.Times, Reader.AnimatedValues[Each.Move->Value], true, Each.Move->Property == ENodeProperty::Rotation ? Time_Key : Time_Plain);
            }
            Sample(Node, Active, Out, [](const FNodeProperties& Properties, double) { return Properties.Rotation(); });
        }

        void SampleScale(int32 Node, FSamples<FDVector3>& Out) const
        {
            const FNodeSource& Source = Reader.NodeSources[Node];
            FActiveMoves    Active = Pick(Node, [](ENodeProperty Property) { return Property == ENodeProperty::Scaling; });
            FInheritedScale Scale(*this, Source.bScaleHelper ? Reader.NodeSources[Source.Parent].ScaleSource : Constants::kIndexNone);
            const bool bMovingScale = Scale.IsMoving();
            Out.Times.Reset();
            Scale.AddTimes(Out.Times);
            for (const FActiveMove& Each : Active)
            {
                AddTimes(Out.Times, Reader.AnimatedValues[Each.Move->Value], bMovingScale, Time_Key);
            }
            Sample(Node, Active, Out, [&](const FNodeProperties& Properties, double Time) { return Properties[ENodeProperty::Scaling] * Scale.At(Time); });
        }

        // Moves a sample beside a jump a moment away from it. Returns false when there is no room before the next sample over.
        static bool StepAside(double& Time, uint32 Flags, double Previous, double Next)
        {
            constexpr double kStep  = 0.001;
            constexpr double kSlack = 1.0 + 4.0 * static_cast<double>(TNumericLimits<float>::Epsilon());
            const auto Later   = [](double T) { return Math::Max(T + kStep, T > 0.0 ? T * kSlack : T / kSlack); };
            const auto Earlier = [](double T) { return Math::Min(T - kStep, T > 0.0 ? T / kSlack : T * kSlack); };
            if ((Flags & Time_Before) != 0)
            {
                Time = Earlier(Time);
                return Time > Later(Previous);
            }
            Time = Later(Time);
            return Time < Earlier(Next);
        }

        template <typename T>
        void Store(const FSamples<T>& Samples, FFbxFile::TKeys<T>& Keys) const
        {
            const double Ticks = Reader.TicksPerSecond;
            const auto FromStart = [&](double Time) { return Range.x > 0.0 ? std::rint(Time * Ticks - Range.x * Ticks) / Ticks : Time; };
            const int32 Count = Samples.Times.Num();
            Keys.Times.Reserve(Count);
            Keys.Values.Reserve(Count);
            double Previous = FromStart(Samples.Times[0].Time);
            for (int32 i = 0; i < Count; ++i)
            {
                double Time = FromStart(Samples.Times[i].Time);
                const bool bJump = (Samples.Times[i].Flags & Time_Jump) != 0;
                if (bJump && !StepAside(Time, Samples.Times[i].Flags, Previous, i + 1 < Count ? FromStart(Samples.Times[i + 1].Time) : static_cast<double>(INFINITY)))
                {
                    continue;
                }
                T Value = Samples.Values[i];
                if constexpr (std::is_same_v<T, FDoubleQuat>)
                {
                    Value = !Keys.Values.IsEmpty() && Math::Dot(Value, Keys.Values.Last()) < 0.0 ? -Value : Value;
                }
                Keys.Times.Add(Time);
                Keys.Values.Add(Value);
                Previous = Time;
            }
        }

        const FFbxReader&            Reader;
        FDVector2                    Range;
        // The same, but empty for a clip that ends before it starts.
        FDVector2                    Playback = FDVector2(0.0);
        TVector<FLayer>              Layers;
        TVector<FMove>               Moves;
        TVector<FBlendMove>          BlendMoves;
        TVector<FSampleTime>         WeightTimes;
        TVector<FSamples<FDVector3>> HelperScales;
    };

    void FFbxReader::ReadClips()
    {
        TVector<int32> Sources;
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Clip)
            {
                Sources.Add(Object);
            }
        }

        File.Clips.SetNum(Sources.Num());
        TVector<TUniquePtr<FClipBaker>> Bakers(Sources.Num());
        Jobs::ParallelFor(static_cast<uint32>(Sources.Num()), [&](uint32 i)
        {
            File.Clips[i].Name = Objects[Sources[i]].Name;
            Bakers[i] = MakeUnique<FClipBaker>(*this, Sources[i]);
            Bakers[i]->Prepare(File.Clips[i]);
            Bakers[i]->BakeBlends(File.Clips[i]);
        }, 1);

        // The tracks of every clip go in one list, so that a few long clips keep all threads busy as well as many short ones.
        struct FTrackToBake
        {
            const FClipBaker* Baker;
            FFbxFile::FTrack* Track;
        };
        TVector<FTrackToBake> Tracks;
        for (int32 i = 0; i < Sources.Num(); ++i)
        {
            for (FFbxFile::FTrack& Track : File.Clips[i].Tracks)
            {
                Tracks.Add({ Bakers[i].Get(), &Track });
            }
        }
        constexpr uint32 kWorthSharing = 4;
        Jobs::ParallelFor(static_cast<uint32>(Tracks.Num()), [&](uint32 i) { Tracks[i].Baker->Bake(*Tracks[i].Track); }, kWorthSharing);
    }

    // Start and end in seconds. A clip without properties of its own has them in the take of its name.
    FDVector2 FFbxReader::FindClipRange(int32 Object) const
    {
        const FFbxObjects::FObject& Clip = Objects[Object];
        const bool bOldTake = Document.Version() < FFbxObjects::kFirstWithIds;
        int32 Take = bOldTake ? Clip.Source : Constants::kIndexNone;
        const bool bHasOwn = Clip.Properties != Constants::kIndexNone && Document.Children(Clip.Properties).begin() != Document.Children(Clip.Properties).end();
        const int32 Takes = Document.Find(FFbxDocument::kRoot, "Takes");
        if (!bOldTake && !bHasOwn && Takes != Constants::kIndexNone)
        {
            for (const int32 Node : Document.Children(Takes))
            {
                Take = Take == Constants::kIndexNone && Document.Name(Node) == "Take" && Document.Text(Node) == Clip.Name ? Node : Take;
            }
        }

        struct FRangeNames { FStringView Take, Start, Stop; };
        constexpr FRangeNames kRanges[] = { { "LocalTime", "LocalStart", "LocalStop" }, { "ReferenceTime", "ReferenceStart", "ReferenceStop" } };
        for (const FRangeNames& Names : kRanges)
        {
            const int32 Node = Document.Find(Take, Names.Take);
            if (Node != Constants::kIndexNone && Document.IsNumber(Node, 0) && Document.IsNumber(Node, 1))
            {
                return FDVector2(static_cast<double>(Document.Integer(Node, 0)), static_cast<double>(Document.Integer(Node, 1))) / TicksPerSecond;
            }
            if (Objects.Has(Object, Names.Start) && Objects.Has(Object, Names.Stop))
            {
                return FDVector2(static_cast<double>(Objects.Integer(Object, Names.Start, 0)), static_cast<double>(Objects.Integer(Object, Names.Stop, 0))) / TicksPerSecond;
            }
        }
        return FDVector2(0.0);
    }
}
