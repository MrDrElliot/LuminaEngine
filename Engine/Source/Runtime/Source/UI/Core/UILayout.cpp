#include "UILayout.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIControl.h"
#include "UI/Core/UIScrollbars.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        // Room given to an element that is asked how wide it would like to be.
        constexpr float kPlentyOfRoom = 10000.0f;
        constexpr float kUnlimited = FLT_MAX;
        constexpr float kScrollTolerance = 0.5f;
        constexpr FVector2 kReplacedSize{ 300.0f, 150.0f };
        // A page first tries without scrollbars, then with one, then with both.
        constexpr int32 kScrollbarAttempts = 3;

        enum class EFormat : uint8 { None, Block, Flex, Table, Replaced };
        enum class EBoxRole : uint8 { Block, Unaligned, Inline };

        FVector2 LargerOf(FVector2 A, FVector2 B) { return FVector2(Math::Max(A.x, B.x), Math::Max(A.y, B.y)); }

        float WithoutFrame(float Size, float Frame) { return Size < 0.0f || Size >= kUnlimited ? Size : Math::Max(0.0f, Size - Frame); }

        // Unlike the usual clamp this lets a minimum win over a smaller maximum without complaint.
        float KeepWithin(float Value, float Least, float Most) { return Value < Least ? Least : Value > Most ? Most : Value; }

        bool IsStretchedLater(EUIVerticalAlign Align) { return Align == EUIVerticalAlign::Top || Align == EUIVerticalAlign::Center || Align == EUIVerticalAlign::Bottom; }

        struct FContainer
        {
            FUIElement*         Element = nullptr;
            FContainer*         Parent = nullptr;
            // Set when the element is formatted on its own.
            FUIFormattingCache* Cache = nullptr;
            FUIBox              Box;
            // How much of the padding box the vertical and the horizontal scrollbar take.
            FVector2            Scrollbar{ 0.0f, 0.0f };
            bool                bScrolls = false;
            bool                bContainsPositioned = false;
            // Nothing is written to elements while only sizes are asked for.
            bool                bMeasuring = false;
            bool                bFitWidth = false;
            TVector<FUIElement*, 4>   Relative;
            TVector<FUIPositioned, 2> Positioned;
        };

        // Boxes taken out of the flow of one block and everything in it, which text flows around.
        struct FFloats
        {
            struct FBox { FVector2 Offset, Size; };

            TVector<FBox, 2> Sides[2];
            FVector2         MarginEnd{ 0.0f, 0.0f };
            FVector2         OverflowEnd{ 0.0f, 0.0f };

            NODISCARD bool IsEmpty() const { return Sides[0].IsEmpty() && Sides[1].IsEmpty(); }

            void Place(EUIFloat Side, FVector2 MarginAt, FVector2 MarginSize, FVector2 OverflowAt, FVector2 OverflowSize)
            {
                Sides[Side == EUIFloat::Left ? 0 : 1].Add({ MarginAt, MarginSize });
                OverflowEnd = LargerOf(OverflowEnd, OverflowAt + OverflowSize);
                MarginEnd = LargerOf(MarginEnd, MarginAt + MarginSize);
            }

            NODISCARD float ClearedCursor(float Cursor, EUIClear Clear) const
            {
                for (int32 Side = 0; Side < 2; ++Side)
                {
                    if (Clear == EUIClear::Both || Clear == (Side == 0 ? EUIClear::Left : EUIClear::Right))
                    {
                        for (const FBox& Box : Sides[Side])
                        {
                            Cursor = Math::Max(Cursor, Box.Offset.y + Box.Size.y);
                        }
                    }
                }
                return Cursor;
            }

            // Finds the first spot from Cursor down where a box of Size fits between the edges.
            NODISCARD FVector2 NextSpot(float EdgeLeft, float EdgeRight, float Cursor, FVector2 Size, bool bNoWrap, bool bToRight, float& OutWidth) const
            {
                while (true)
                {
                    FVector2 At(bToRight ? EdgeRight - Size.x : EdgeLeft, Cursor);
                    float Next = kUnlimited;
                    bool bRetry = false;
                    const auto Beside = [&](const FBox& Box) { return Box.Offset.y + Box.Size.y > At.y && Box.Offset.y < At.y + Size.y; };
                    for (const FBox& Box : Sides[bToRight ? 1 : 0])
                    {
                        if (!Beside(Box))
                        {
                            continue;
                        }
                        const float Edge = bToRight ? Box.Offset.x - Size.x : Box.Offset.x + Box.Size.x;
                        if (bToRight ? At.x > Edge : At.x < Edge)
                        {
                            At.x = Edge;
                            if (!bNoWrap)
                            {
                                Next = Math::Min(Next, Box.Offset.y + Box.Size.y);
                                if (At.x < EdgeLeft || At.x + Size.x > EdgeRight)
                                {
                                    bRetry = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (bRetry)
                    {
                        Cursor = Next;
                        continue;
                    }
                    OutWidth = bToRight ? At.x + Size.x - EdgeLeft : EdgeRight - At.x;
                    for (const FBox& Box : Sides[bToRight ? 0 : 1])
                    {
                        if (!Beside(Box))
                        {
                            continue;
                        }
                        OutWidth = Math::Min(OutWidth, bToRight ? At.x + Size.x - (Box.Offset.x + Box.Size.x) : Box.Offset.x - At.x);
                        const bool bHit = bToRight ? At.x < Box.Offset.x + Box.Size.x : At.x + Size.x > Box.Offset.x;
                        if (bHit && !bNoWrap)
                        {
                            Next = Math::Min(Next, Box.Offset.y + Box.Size.y);
                            bRetry = true;
                            break;
                        }
                    }
                    if (bNoWrap || !bRetry)
                    {
                        return At;
                    }
                    Cursor = Next;
                }
            }

            NODISCARD float FitWidth(float EdgeLeft, float EdgeRight) const
            {
                float Left = 0.0f;
                float Right = 0.0f;
                for (const FBox& Box : Sides[0])
                {
                    Left = Math::Max(Left, Box.Offset.x - EdgeLeft + Box.Size.x);
                }
                for (const FBox& Box : Sides[1])
                {
                    Right = Math::Max(Right, EdgeRight - Box.Offset.x);
                }
                return Left + Right;
            }
        };

        enum class EInline : uint8 { Text, Atomic, Box };

        // Something that sits on a line of text, possibly on several.
        struct FInlineItem
        {
            FUIElement*      Element = nullptr;
            EInline          Kind = EInline::Text;
            EUIVerticalAlign Align = EUIVerticalAlign::Baseline;
            FUIBox           Box;
            float            Above = 0.0f;
            float            Below = 0.0f;
            // How much lower its baseline is than that of the box around it.
            float            Lowered = 0.0f;
            float            SpacingLeft = 0.0f;
            float            SpacingRight = 0.0f;
            float            BaselineToBorder = 0.0f;
            FVector2         FirstAt{ 0.0f, 0.0f };
            int32            Pieces = 0;
        };

        // The part of an item that is on one line.
        struct FPiece
        {
            int32            Item = -1;
            EInline          Kind = EInline::Text;
            EUIVerticalAlign Align = EUIVerticalAlign::Baseline;
            FVector2         At{ 0.0f, 0.0f };
            float            Width = -1.0f;
            int32            Parent = -1;
            int32            AlignedRoot = -1;
            int32            End = 0;
            int32            Text = -1;
            int32            Ordinal = 0;
            bool             bSplitLeft = false;
            bool             bSplitRight = false;
            bool             bHasContent = false;
            float            Lowered = 0.0f;
            float            Ascent = 0.0f;
            float            Descent = 0.0f;
        };

        struct FLineBox
        {
            FVector2           At{ 0.0f, 0.0f };
            float              Width = 0.0f;
            float              LeastHeight = 0.0f;
            float              Cursor = 0.0f;
            float              OpenLeft = 0.0f;
            float              Above = 0.0f;
            int32              OpenLeaf = -1;
            bool               bHasContent = false;
            TVector<FPiece, 8> Pieces;
        };

        // Consecutive lines without a block in between.
        struct FLines
        {
            FVector2     At{ 0.0f, 0.0f };
            float        Width = 0.0f;
            float        Cursor = 0.0f;
            float        LineHeight = 0.0f;
            float        Above = 0.0f;
            float        Below = 0.0f;
            bool         bWrap = true;
            EUITextAlign Align = EUITextAlign::Left;
            bool         bLineOpen = false;
            FLineBox     Line;
            float        Widest = 0.0f;
            float        Reach = 0.0f;
        };

        // What a block shares with every plain block inside of it.
        struct FFlow
        {
            FFloats                 Floats;
            TVector<FInlineItem, 8> Items;
            TVector<FString>        Texts;

            void Reset()
            {
                Floats = FFloats();
                Items.Reset();
                Texts.Reset();
            }
        };

        struct FQueuedFloat
        {
            FUIElement* Element = nullptr;
            FUIBox      Box;
            FVector2    Overflow{ 0.0f, 0.0f };
        };

        struct FBlock : FContainer
        {
            FFlow*   Flow = nullptr;
            FBlock*  Outer = nullptr;
            // The border corner, from the border corner of the outermost block of the flow.
            FVector2 At{ 0.0f, 0.0f };
            float    LeastHeight = 0.0f;
            float    MostHeight = kUnlimited;
            float    Cursor = 0.0f;
            FVector2 InnerSize{ 0.0f, 0.0f };
            FVector2 InnerMarginSize{ 0.0f, 0.0f };
            float    WidestChild = 0.0f;
            // Only the margins of two boxes right after each other fold into one.
            bool     bAfterBox = false;
            float    MarginBefore = 0.0f;
            bool     bLinesOpen = false;
            FLines   Lines;
            // An inline box that a block inside of it cut in two.
            bool     bInterrupted = false;
            FLineBox Interrupted;
            TVector<FQueuedFloat, 1> QueuedFloats;
            bool     bLastLine = false;
            float    LastLine = 0.0f;

            void Restart()
            {
                Cursor = 0.0f;
                InnerSize = InnerMarginSize = FVector2(0.0f, 0.0f);
                WidestChild = 0.0f;
                bAfterBox = bLinesOpen = bInterrupted = bLastLine = false;
                QueuedFloats.Reset();
            }
        };

        struct FAxis
        {
            FUILength Size, Least, Most;
            FUILength MarginA, MarginB, PaddingA, PaddingB;
            float     BorderA = 0.0f;
            float     BorderB = 0.0f;
        };

        FAxis AxisOf(const FUIBoxStyle& Style, bool bHorizontal)
        {
            const int32 A = bHorizontal ? UILeft : UITop;
            const int32 B = bHorizontal ? UIRight : UIBottom;
            return FAxis{ bHorizontal ? Style.Width : Style.Height, bHorizontal ? Style.MinWidth : Style.MinHeight, bHorizontal ? Style.MaxWidth : Style.MaxHeight,
                Style.Margin[A], Style.Margin[B], Style.Padding[A], Style.Padding[B], Style.Border[A], Style.Border[B] };
        }

        struct FFlexSide
        {
            bool  bAutoMarginA = false;
            bool  bAutoMarginB = false;
            bool  bAutoSize = false;
            float MarginA = 0.0f;
            float MarginB = 0.0f;
            // Margin, border and padding together, before the content and in total.
            float EdgesA = 0.0f;
            float Edges = 0.0f;
            float Least = 0.0f;
            float Most = kUnlimited;
        };

        struct FFlexItem
        {
            FUIElement* Element = nullptr;
            FUIBox      Box;
            FFlexSide   Main;
            FFlexSide   Cross;
            float       Grow = 0.0f;
            float       Shrink = 0.0f;
            EUIAlign    Align = EUIAlign::Stretch;
            float       InnerBase = 0.0f;
            float       Base = 0.0f;
            float       Wanted = 0.0f;
            float       MainSize = 0.0f;
            float       Violation = 0.0f;
            bool        bFrozen = false;
            float       SpaceA = 0.0f;
            float       SpaceB = 0.0f;
            float       MainAt = 0.0f;
            float       WantedCross = 0.0f;
            float       CrossSize = 0.0f;
            float       CrossAt = 0.0f;
            float       BaselineTop = -kUnlimited;

            NODISCARD float InnerMain() const { return Math::Max(MainSize - Main.Edges, 0.0f); }
            NODISCARD float InnerCross() const { return Math::Max(CrossSize - Cross.Edges, 0.0f); }
        };

        struct FFlexLine
        {
            TSpan<FFlexItem> Items;
            float            Wanted = 0.0f;
            float            Cross = 0.0f;
            float            SpaceA = 0.0f;
            float            SpaceB = 0.0f;
            float            At = 0.0f;
        };

        template<typename TItems, typename F>
        float SumOf(const TItems& Items, F&& Value)
        {
            float Sum = 0.0f;
            for (const auto& Item : Items)
            {
                Sum += Value(Item);
            }
            return Sum;
        }

        // Hands free space out before, between and after a row of things.
        template<typename TItems>
        void Distribute(TItems& Items, EUIDistribute How, float Free)
        {
            const int32 Count = int32(Items.Num());
            const auto Each = [&](float PerEdge, float First, float Last)
            {
                for (int32 Index = 0; Index < Count; ++Index)
                {
                    Items[Index].SpaceA = Index == 0 ? First : PerEdge;
                    Items[Index].SpaceB = Index == Count - 1 ? Last : PerEdge;
                }
            };
            switch (How)
            {
            case EUIDistribute::SpaceBetween:
                if (Count > 1)
                {
                    Each(Free / float(2 * Count - 2), 0.0f, 0.0f);
                    return;
                }
                [[fallthrough]];
            case EUIDistribute::FlexStart:
                Items[Count - 1].SpaceB = Free;
                return;
            case EUIDistribute::FlexEnd:
                Items[0].SpaceA = Free;
                return;
            case EUIDistribute::Center:
                Items[0].SpaceA = Free * 0.5f;
                Items[Count - 1].SpaceB = Free * 0.5f;
                return;
            case EUIDistribute::SpaceAround:
            {
                const float PerEdge = Free / float(2 * Count);
                Each(PerEdge, PerEdge, PerEdge);
                return;
            }
            case EUIDistribute::SpaceEvenly:
            {
                const float PerEdge = Free / float(2 * (Count + 1));
                Each(PerEdge, PerEdge * 2.0f, PerEdge * 2.0f);
                return;
            }
            case EUIDistribute::Stretch:
                return;
            }
        }

        class FFormatter
        {
        public:

            explicit FFormatter(FUIContext& InContext) : Context(InContext), Names(InContext.Resources.Names) {}

            bool Format(FContainer& Parent, FUIElement& Element, const FUIBox* Given, bool bMeasure, bool bAlways, bool bFitWidth, FUILayoutOutput& Out)
            {
                const EFormat Kind = FormatOf(Element, bAlways);
                if (Kind == EFormat::None)
                {
                    return false;
                }
                FUILayoutInput Input;
                Input.Containing = ContainingBlock(Parent, Element.Style.Box.Position).Size;
                Input.bFitWidth = bFitWidth;
                Input.bBox = Given != nullptr;
                Input.Box = Given ? *Given : FUIBox();
                const bool bMeasuring = bMeasure || Parent.bMeasuring;
                FUIFormattingCache& Cache = CacheOf(Element);
                if (const FUILayoutOutput* Known = Find(Cache, Input, bMeasuring))
                {
                    Out = *Known;
                    if (!bMeasuring)
                    {
                        for (const FUIPositioned& Entry : Cache.Escaped)
                        {
                            Register(Parent, Entry);
                        }
                    }
                    return true;
                }
                if (!bMeasuring)
                {
                    Cache.bPlaced = false;
                    Cache.Escaped.Reset();
                }
                Out = FUILayoutOutput();
                switch (Kind)
                {
                case EFormat::Block:    FormatBlock(Parent, Element, Given, Input.Containing, bMeasuring, bFitWidth, Cache, Out); break;
                case EFormat::Flex:     FormatFlex(Parent, Element, Given, Input.Containing, bMeasuring, bFitWidth, Cache, Out); break;
                case EFormat::Table:    FormatTable(Parent, Element, Given, Input.Containing, bMeasuring, Cache, Out); break;
                case EFormat::Replaced: FormatReplaced(Element, Given, Input.Containing, bMeasuring, Out); break;
                case EFormat::None:     break;
                }
                Remember(Cache, Input, Out, bMeasuring);
                return true;
            }

            FUIBox BuildBox(FUIElement& Element, FVector2 Containing, EBoxRole Role)
            {
                const FUIBoxStyle& Style = Element.Style.Box;
                FUIBox Box;
                for (int32 Side = 0; Side < 4; ++Side)
                {
                    Box.Padding[Side] = Math::Max(0.0f, Style.Padding[Side].Resolve(Containing.x));
                    Box.Border[Side] = Math::Max(0.0f, Style.Border[Side]);
                }
                FVector2 Size(-1.0f, -1.0f);
                FVector2 Least(0.0f, 0.0f);
                FVector2 Most(kUnlimited, kUnlimited);
                FVector2 Own(-1.0f, -1.0f);
                float Ratio = -1.0f;
                const bool bReplaced = Element.Control && Element.Control->Measure(Own, Ratio);
                if (Role != EBoxRole::Inline || bReplaced)
                {
                    Size = FVector2(Style.Width.ResolveOr(Containing.x, -1.0f), Style.Height.ResolveOr(Containing.y, -1.0f));
                    Limits(Style, Box, Containing, true, Least.x, Most.x);
                    Limits(Style, Box, Containing, false, Least.y, Most.y);
                    if (Style.BoxSizing == EUIBoxSizing::BorderBox)
                    {
                        Size = FVector2(WithoutFrame(Size.x, Box.FrameX()), WithoutFrame(Size.y, Box.FrameY()));
                    }
                    Most = LargerOf(Least, Most);
                    Size.x = Size.x >= 0.0f ? KeepWithin(Size.x, Least.x, Most.x) : Size.x;
                    Size.y = Size.y >= 0.0f ? KeepWithin(Size.y, Least.y, Most.y) : Size.y;
                    if (bReplaced)
                    {
                        Size = ReplacedSize(Size, Least, Most, Own, Ratio);
                    }
                }
                Box.Content = Size;
                if (Role != EBoxRole::Block)
                {
                    for (int32 Side = 0; Side < 4; ++Side)
                    {
                        Box.Margin[Side] = Style.Margin[Side].Resolve(Containing.x);
                    }
                    return Box;
                }
                BlockWidth(Element, Box, Least.x, Most.x, Containing, bReplaced);
                BlockHeight(Style, Box, Least.y, Most.y, Containing.y);
                return Box;
            }

            float FitWidth(FUIElement& Element, FVector2 Containing)
            {
                FUIBox Box = BuildBox(Element, Containing, EBoxRole::Unaligned);
                if (Box.Content.x >= 0.0f)
                {
                    return Box.Content.x;
                }
                if (Element.Style.Box.Display == EUIDisplay::Table || Element.Style.Box.Display == EUIDisplay::InlineTable)
                {
                    return 0.0f;
                }
                const float Available = Containing.x >= 0.0f ? Math::Max(0.0f, Containing.x - Box.FrameX() - Box.MarginX()) : kUnlimited;
                if (Element.Style.Box.Display == EUIDisplay::Flex || Element.Style.Box.Display == EUIDisplay::InlineFlex)
                {
                    return Math::Min(FlexContentSize(Element, CacheOf(Element)).x, Available);
                }
                Box.Content.x = Containing.x + kPlentyOfRoom;
                FContainer Surrounding;
                Surrounding.Box.Content = LargerOf(Containing, FVector2(0.0f, 0.0f));
                Surrounding.bMeasuring = true;
                FUILayoutOutput Out;
                Format(Surrounding, Element, &Box, true, true, true, Out);
                return Math::Min(Out.FitSize.x, Available);
            }

            void FinishScrolling()
            {
                for (FUIElement* Element : Scrolled)
                {
                    const FVector2 Most = Element->ScrollSize() - Element->ClientSize();
                    const FVector2 Kept(Math::Round(Math::Min(Element->ScrollOffset.x, Most.x)), Math::Round(Math::Min(Element->ScrollOffset.y, Most.y)));
                    if (Kept != Element->ScrollOffset)
                    {
                        Element->ScrollOffset = Kept;
                        Element->DirtyOffsets();
                    }
                    UIScrollbars::Arrange(*Element);
                }
            }

        private:

            struct FContaining
            {
                FContainer* Container = nullptr;
                FVector2    Size{ 0.0f, 0.0f };
            };

            // Caches

            static FUIFormattingCache& CacheOf(FUIElement& Element)
            {
                if (!Element.LayoutCache)
                {
                    Element.LayoutCache = MakeUnique<FUIFormattingCache>();
                }
                else if (Element.bLayoutDirty)
                {
                    Element.LayoutCache->Measured.Reset();
                    Element.LayoutCache->NextMeasured = 0;
                    Element.LayoutCache->bPlaced = false;
                }
                Element.bLayoutDirty = false;
                return *Element.LayoutCache;
            }

            static const FUILayoutOutput* Find(const FUIFormattingCache& Cache, const FUILayoutInput& Input, bool bMeasuring)
            {
                if (Cache.bPlaced && Cache.Placed.Input.Answers(Input))
                {
                    return &Cache.Placed.Output;
                }
                for (int32 Index = 0; bMeasuring && Index < Cache.Measured.Num(); ++Index)
                {
                    if (Cache.Measured[Index].Input.Answers(Input))
                    {
                        return &Cache.Measured[Index].Output;
                    }
                }
                return nullptr;
            }

            static void Remember(FUIFormattingCache& Cache, const FUILayoutInput& Input, const FUILayoutOutput& Out, bool bMeasuring)
            {
                if (!bMeasuring)
                {
                    Cache.Placed = { Input, Out };
                    Cache.bPlaced = true;
                    return;
                }
                if (Cache.Measured.Num() < FUIFormattingCache::kMostMeasured)
                {
                    Cache.Measured.Add({ Input, Out });
                    return;
                }
                Cache.Measured[Cache.NextMeasured] = { Input, Out };
                Cache.NextMeasured = (Cache.NextMeasured + 1) % FUIFormattingCache::kMostMeasured;
            }

            // Boxes

            static EFormat FormatOf(FUIElement& Element, bool bAlways)
            {
                FVector2 Size;
                float Ratio;
                if (Element.Control && Element.Control->Measure(Size, Ratio))
                {
                    return EFormat::Replaced;
                }
                const FUIBoxStyle& Style = Element.Style.Box;
                switch (Style.Display)
                {
                case EUIDisplay::Flex:
                case EUIDisplay::InlineFlex:
                    return EFormat::Flex;
                case EUIDisplay::Table:
                case EUIDisplay::InlineTable:
                    return EFormat::Table;
                case EUIDisplay::InlineBlock:
                case EUIDisplay::FlowRoot:
                case EUIDisplay::TableCell:
                    return EFormat::Block;
                default:
                    break;
                }
                const bool bOwn = Style.Float != EUIFloat::None || Style.IsOutOfFlow() || Style.IsScrollContainer() || !Element.Parent || Element.Parent->Style.Box.Display == EUIDisplay::Flex;
                return bOwn || bAlways ? EFormat::Block : EFormat::None;
            }

            static void Limits(const FUIBoxStyle& Style, const FUIBox& Box, FVector2 Containing, bool bHorizontal, float& Least, float& Most)
            {
                const float Base = bHorizontal ? Containing.x : Containing.y;
                Least = (bHorizontal ? Style.MinWidth : Style.MinHeight).ResolveOr(Base, 0.0f);
                Most = (bHorizontal ? Style.MaxWidth : Style.MaxHeight).ResolveOr(Base, kUnlimited);
                if (Style.BoxSizing == EUIBoxSizing::BorderBox)
                {
                    const float Frame = bHorizontal ? Box.FrameX() : Box.FrameY();
                    Least = WithoutFrame(Least, Frame);
                    Most = WithoutFrame(Most, Frame);
                }
            }

            static FContaining ContainingBlock(FContainer& Parent, EUIPosition Position)
            {
                if (Position == EUIPosition::Absolute || Position == EUIPosition::Fixed)
                {
                    FContainer* Container = &Parent;
                    while (Container->Parent && !Container->bContainsPositioned)
                    {
                        Container = Container->Parent;
                    }
                    return { Container, Container->Box.PaddingSize() };
                }
                FVector2 Size = Parent.Box.Content;
                Size.x = Size.x >= 0.0f ? Math::Max(Size.x - Parent.Scrollbar.x, 0.0f) : Size.x;
                Size.y = Size.y >= 0.0f ? Math::Max(Size.y - Parent.Scrollbar.y, 0.0f) : Size.y;
                return { &Parent, Size };
            }

            static FVector2 ReplacedSize(FVector2 Given, FVector2 Least, FVector2 Most, FVector2 Own, float Ratio)
            {
                const bool bAutoX = Given.x < 0.0f;
                const bool bAutoY = Given.y < 0.0f;
                FVector2 Size(bAutoX ? Own.x : Given.x, bAutoY ? Own.y : Given.y);
                Size.x = Size.x < 0.0f ? kReplacedSize.x : Size.x;
                Size.y = Size.y < 0.0f ? kReplacedSize.y : Size.y;
                if (Ratio > 0.0f)
                {
                    if (bAutoX && !bAutoY)
                    {
                        Size.x = Size.y * Ratio;
                    }
                    else if (bAutoY && !bAutoX)
                    {
                        Size.y = Size.x / Ratio;
                    }
                    else if (bAutoX && bAutoY)
                    {
                        const bool bNarrow = Size.x < Least.x;
                        const bool bWide = Size.x > Most.x;
                        const bool bLow = Size.y < Least.y;
                        const bool bHigh = Size.y > Most.y;
                        if (bNarrow && bLow)
                        {
                            (Least.x <= Least.y * Ratio) ? void(Size.x = Least.y * Ratio) : void(Size.y = Least.x / Ratio);
                        }
                        else if (bWide && bHigh)
                        {
                            (Most.x <= Most.y * Ratio) ? void(Size.y = Most.x / Ratio) : void(Size.x = Most.y * Ratio);
                        }
                        else if (!(bNarrow && bHigh) && !(bWide && bLow))
                        {
                            Size.y = bNarrow ? Least.x / Ratio : bWide ? Most.x / Ratio : Size.y;
                            Size.x = bLow ? Least.y * Ratio : bHigh ? Most.y * Ratio : Size.x;
                        }
                    }
                }
                return FVector2(KeepWithin(Size.x, Least.x, Most.x), KeepWithin(Size.y, Least.y, Most.y));
            }

            void BlockWidth(FUIElement& Element, FUIBox& Box, float Least, float Most, FVector2 Containing, bool bReplaced)
            {
                const FUIBoxStyle& Style = Element.Style.Box;
                const bool bAutoLeft = Style.Margin[UILeft].IsAuto();
                const bool bAutoRight = Style.Margin[UIRight].IsAuto();
                const float Insets = Style.IsOutOfFlow() ? Style.Inset[UILeft].Resolve(Containing.x) + Style.Inset[UIRight].Resolve(Containing.x) : 0.0f;
                Box.Margin[UILeft] = Style.Margin[UILeft].Resolve(Containing.x);
                Box.Margin[UIRight] = Style.Margin[UIRight].Resolve(Containing.x);
                bool bDefinite = Box.Content.x >= 0.0f;
                if (!bDefinite)
                {
                    const bool bOpenInset = Style.Inset[UILeft].IsAuto() || Style.Inset[UIRight].IsAuto();
                    const bool bFit = !bReplaced && (Style.Float != EUIFloat::None || (Style.IsOutOfFlow() && bOpenInset)
                        || Style.Display == EUIDisplay::InlineBlock || Style.Display == EUIDisplay::InlineFlex);
                    Box.Content.x = bFit ? FitWidth(Element, Containing) : Math::Max(0.0f, Containing.x - Insets - Box.FrameX() - Box.MarginX());
                    const float Kept = KeepWithin(Box.Content.x, Least, Most);
                    bDefinite = Kept != Box.Content.x;
                    Box.Content.x = Kept;
                }
                if (bDefinite && (bAutoLeft || bAutoRight))
                {
                    const float Share = (Containing.x - Insets - Box.MarginSize().x) / (bAutoLeft && bAutoRight ? 2.0f : 1.0f);
                    Box.Margin[UILeft] = bAutoLeft ? Share : Box.Margin[UILeft];
                    Box.Margin[UIRight] = bAutoRight ? Share : Box.Margin[UIRight];
                }
            }

            static void BlockHeight(const FUIBoxStyle& Style, FUIBox& Box, float Least, float Most, float Containing)
            {
                const bool bAutoTop = Style.Margin[UITop].IsAuto();
                const bool bAutoBottom = Style.Margin[UIBottom].IsAuto();
                const float Insets = Style.IsOutOfFlow() ? Style.Inset[UITop].Resolve(Containing) + Style.Inset[UIBottom].Resolve(Containing) : 0.0f;
                Box.Margin[UITop] = Style.Margin[UITop].Resolve(Containing);
                Box.Margin[UIBottom] = Style.Margin[UIBottom].Resolve(Containing);
                bool bDefinite = Box.Content.y >= 0.0f;
                if (!bDefinite)
                {
                    Box.Content.y = -1.0f;
                    if (!Style.IsOutOfFlow() || Style.Inset[UITop].IsAuto() || Style.Inset[UIBottom].IsAuto())
                    {
                        return;
                    }
                    Box.Content.y = Math::Max(0.0f, Containing - Insets - Box.FrameY() - Box.MarginY());
                    const float Kept = KeepWithin(Box.Content.y, Least, Most);
                    bDefinite = Kept != Box.Content.y;
                    Box.Content.y = Kept;
                }
                if (bDefinite && (bAutoTop || bAutoBottom))
                {
                    const float Share = (Containing - Insets - Box.MarginSize().y) / (bAutoTop && bAutoBottom ? 2.0f : 1.0f);
                    Box.Margin[UITop] = bAutoTop ? Share : Box.Margin[UITop];
                    Box.Margin[UIBottom] = bAutoBottom ? Share : Box.Margin[UIBottom];
                }
            }

            // Containers

            void Begin(FContainer& Container, FContainer& Parent, FUIElement& Element, bool bMeasuring, bool bFitWidth, FUIFormattingCache* Cache)
            {
                Container.Element = &Element;
                Container.Parent = &Parent;
                Container.Cache = Cache;
                Container.bMeasuring = bMeasuring;
                Container.bFitWidth = bFitWidth;
                Container.bScrolls = Element.Style.Box.IsScrollContainer();
                Container.bContainsPositioned = Element.Style.Box.Position != EUIPosition::Static || Element.Style.Paint.ContainsPositioned();
            }

            void ResetScrollbars(FContainer& Container)
            {
                Container.Scrollbar = FVector2(0.0f, 0.0f);
                const FUIBoxStyle& Style = Container.Element->Style.Box;
                if (Style.OverflowX == EUIOverflow::Scroll)
                {
                    Container.Scrollbar.y = UIScrollbars::Thickness(*Container.Element, false, Container.Box.PaddingSize().x);
                }
                if (Style.OverflowY == EUIOverflow::Scroll)
                {
                    Container.Scrollbar.x = UIScrollbars::Thickness(*Container.Element, true, Container.Box.PaddingSize().x);
                }
            }

            static FVector2 PaddingEnd(const FUIBox& Box) { return FVector2(Box.Padding[UIRight], Box.Padding[UIBottom]); }

            // Returns false when a scrollbar appeared that leaves less room for what was already placed.
            bool CatchOverflow(FContainer& Container, FVector2 Visible, FVector2 Scrollable, const FUIBox& Box, float MostHeight)
            {
                if (!Container.bScrolls)
                {
                    return true;
                }
                const FUIBoxStyle& Style = Container.Element->Style.Box;
                const FVector2 Needed = LargerOf(Visible, Scrollable + PaddingEnd(Box));
                FVector2 Room = Box.Content;
                Room.y = Room.y < 0.0f ? MostHeight : Room.y;
                Room.y = Room.y < 0.0f ? kUnlimited : Room.y;
                Room += PaddingEnd(Box);
                bool bChanged = false;
                if (Style.OverflowX == EUIOverflow::Auto && Needed.x > Room.x + kScrollTolerance && Container.Scrollbar.y == 0.0f)
                {
                    Container.Scrollbar.y = UIScrollbars::Thickness(*Container.Element, false, Box.PaddingSize().x);
                    bChanged |= Container.Scrollbar.y != 0.0f;
                    Room.y -= Container.Scrollbar.y;
                }
                if (Style.OverflowY == EUIOverflow::Auto && Needed.y > Room.y + kScrollTolerance && Container.Scrollbar.x == 0.0f)
                {
                    Container.Scrollbar.x = UIScrollbars::Thickness(*Container.Element, true, Box.PaddingSize().x);
                    bChanged |= Container.Scrollbar.x != 0.0f;
                }
                return !bChanged;
            }

            bool SubmitBox(FContainer& Container, FVector2 Visible, FVector2 Scrollable, const FUIBox& Box, float MostHeight, FVector2& OutOverflow)
            {
                if (!CatchOverflow(Container, Visible, Scrollable, Box, MostHeight))
                {
                    return false;
                }
                const FVector2 Start(Box.Padding[UILeft], Box.Padding[UITop]);
                OutOverflow = Container.bScrolls ? Box.BorderSize() : LargerOf(Box.BorderSize(), Visible + Box.PaddingOffset() + Start);
                if (Container.bMeasuring)
                {
                    return true;
                }
                FUIElement& Element = *Container.Element;
                const FVector2 Reach = LargerOf(Box.PaddingSize() - Container.Scrollbar, Start + LargerOf(Visible, Scrollable + PaddingEnd(Box)));
                PlaceBox(Element, Box);
                if (Container.bScrolls || Element.ScrollbarSize != FVector2(0.0f, 0.0f))
                {
                    Scrolled.AddUnique(&Element);
                    Element.bPaintDirty |= Element.ScrollbarSize != Container.Scrollbar;
                }
                Element.ScrollbarSize = Container.Scrollbar;
                Element.ScrollableSize = Reach;
                return true;
            }

            static void Register(FContainer& From, const FUIPositioned& Entry)
            {
                FContainer* To = &From;
                while (To->Parent && !To->bContainsPositioned)
                {
                    if (To->Cache)
                    {
                        AddOrReplace(To->Cache->Escaped, Entry);
                    }
                    To = To->Parent;
                }
                AddOrReplace(To->Positioned, Entry);
            }

            template<typename TList>
            static void AddOrReplace(TList& List, const FUIPositioned& Entry)
            {
                const int32 Index = List.IndexOfByPredicate([&](const FUIPositioned& Other) { return Other.Element == Entry.Element; });
                if (Index >= 0)
                {
                    List[Index] = Entry;
                }
                else
                {
                    List.Add(Entry);
                }
            }

            // Places what is positioned against this container, now that its size is settled.
            void ClosePositioned(FContainer& Container)
            {
                if (Container.bMeasuring)
                {
                    return;
                }
                for (FUIElement* Element : Container.Relative)
                {
                    UpdateRelative(*Element);
                }
                Container.Relative.Reset();
                while (!Container.Positioned.IsEmpty())
                {
                    TVector<FUIPositioned, 2> Entries = std::move(Container.Positioned);
                    Container.Positioned.Reset();
                    for (const FUIPositioned& Entry : Entries)
                    {
                        FVector2 At = Entry.Static;
                        for (const FUIElement* Ancestor = Entry.StaticParent; Ancestor && Ancestor != Container.Element; Ancestor = Ancestor->OffsetParent)
                        {
                            At += Ancestor->Offset + Ancestor->RelativeOffset;
                        }
                        FUILayoutOutput Out;
                        Format(Container, *Entry.Element, nullptr, false, true, false, Out);
                        PlaceOffset(*Entry.Element, At + FVector2(Out.Box.Margin[UILeft], Out.Box.Margin[UITop]), Container.Element);
                    }
                }
            }

            // Elements

            static void PlaceBox(FUIElement& Element, const FUIBox& Box)
            {
                if (!(Element.Box == Box) || !Element.ExtraBoxes.IsEmpty())
                {
                    Element.Box = Box;
                    Element.ExtraBoxes.Reset();
                    Element.DirtyPaint();
                    Element.Document->bOffsetsDirty = true;
                }
            }

            static void UpdateRelative(FUIElement& Element)
            {
                FVector2 Relative(0.0f, 0.0f);
                const FUIBoxStyle& Style = Element.Style.Box;
                if (Style.Position == EUIPosition::Relative && Element.OffsetParent && !Element.bText)
                {
                    const FVector2 Base = Element.OffsetParent->Box.Content;
                    Relative.x = !Style.Inset[UILeft].IsAuto() ? Style.Inset[UILeft].Resolve(Base.x) : -Style.Inset[UIRight].Resolve(Base.x);
                    Relative.y = !Style.Inset[UITop].IsAuto() ? Style.Inset[UITop].Resolve(Base.y) : -Style.Inset[UIBottom].Resolve(Base.y);
                }
                if (Relative != Element.RelativeOffset)
                {
                    Element.RelativeOffset = Relative;
                    Element.DirtyOffsets();
                }
            }

        public:

            static void PlaceOffset(FUIElement& Element, FVector2 At, FUIElement* OffsetParent)
            {
                const FUIBoxStyle& Style = Element.Style.Box;
                if (!Element.bText && Style.IsOutOfFlow() && OffsetParent)
                {
                    const FUIBox& Around = OffsetParent->Box;
                    const FVector2 Base = Around.PaddingSize();
                    const FVector2 Size = Element.Box.BorderSize();
                    if (!Style.Inset[UILeft].IsAuto())
                    {
                        At.x = Around.Border[UILeft] + Style.Inset[UILeft].Resolve(Base.x) + Element.Box.Margin[UILeft];
                    }
                    else if (!Style.Inset[UIRight].IsAuto())
                    {
                        At.x = Base.x + Around.Border[UILeft] - (Style.Inset[UIRight].Resolve(Base.x) + Size.x + Element.Box.Margin[UIRight]);
                    }
                    if (!Style.Inset[UITop].IsAuto())
                    {
                        At.y = Around.Border[UITop] + Style.Inset[UITop].Resolve(Base.y) + Element.Box.Margin[UITop];
                    }
                    else if (!Style.Inset[UIBottom].IsAuto())
                    {
                        At.y = Base.y + Around.Border[UITop] - (Style.Inset[UIBottom].Resolve(Base.y) + Size.y + Element.Box.Margin[UIBottom]);
                    }
                }
                if (Element.Offset != At || Element.OffsetParent != OffsetParent)
                {
                    Element.Offset = At;
                    Element.OffsetParent = OffsetParent;
                    Element.DirtyOffsets();
                }
                UpdateRelative(Element);
            }

        private:

            void FormatReplaced(FUIElement& Element, const FUIBox* Given, FVector2 Containing, bool bMeasuring, FUILayoutOutput& Out)
            {
                Out.Box = Given ? *Given : BuildBox(Element, Containing, EBoxRole::Block);
                Out.FitSize = Out.Box.Content;
                if (bMeasuring)
                {
                    return;
                }
                PlaceBox(Element, Out.Box);
                Element.ScrollableSize = Out.Box.PaddingSize();
                Element.Control->OnLayout();
                Element.Baseline = Out.Baseline;
                if (Algo::AnyOf(ChildrenOf(Element), [](const FUIElement*) { return true; }))
                {
                    FContainer Surrounding;
                    Surrounding.Box = Out.Box;
                    FUILayoutOutput Ignored;
                    FormatBlock(Surrounding, Element, &Out.Box, Out.Box.Content, false, false, *Element.LayoutCache, Ignored);
                }
            }

            // Everything written inside of an element that takes up room.
            static TVector<FUIElement*, 16> ChildrenOf(FUIElement& Element)
            {
                TVector<FUIElement*, 16> Children;
                for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
                {
                    if (!Child->bInternal)
                    {
                        Children.Add(Child);
                    }
                }
                return Children;
            }

            // Blocks

            void FormatBlock(FContainer& Parent, FUIElement& Element, const FUIBox* Given, FVector2 Containing, bool bMeasuring, bool bFitWidth, FUIFormattingCache& Cache, FUILayoutOutput& Out)
            {
                FFlow Flow;
                FBlock Block;
                Begin(Block, Parent, Element, bMeasuring, bFitWidth, &Cache);
                Block.Flow = &Flow;
                Block.Box = Given ? *Given : BuildBox(Element, Containing, EBoxRole::Block);
                HeightLimits(Block, Containing.y);
                ResetScrollbars(Block);
                for (int32 Attempt = 0; Attempt < kScrollbarAttempts; ++Attempt)
                {
                    if (FormatInside(Block, Element) && CloseBlock(Block, Out))
                    {
                        break;
                    }
                    Flow.Reset();
                    Block.Restart();
                }
            }

            static void HeightLimits(FBlock& Block, float Containing)
            {
                if (Block.Box.Content.y >= 0.0f)
                {
                    Block.LeastHeight = Block.MostHeight = Block.Box.Content.y;
                    return;
                }
                Limits(Block.Element->Style.Box, Block.Box, FVector2(0.0f, Containing), false, Block.LeastHeight, Block.MostHeight);
            }

            bool FormatInside(FBlock& Block, FUIElement& Element)
            {
                if (Element.bText)
                {
                    AddInline(Block, Element, FUIBox{ FVector2(-1.0f, -1.0f) }, 0.0f);
                    return true;
                }
                for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
                {
                    if (!Child->bInternal && !FormatChild(Block, *Child))
                    {
                        return false;
                    }
                }
                return true;
            }

            bool FormatChild(FBlock& Block, FUIElement& Child)
            {
                if (Child.bText)
                {
                    Child.bLayoutDirty = false;
                    AddInline(Block, Child, FUIBox{ FVector2(-1.0f, -1.0f) }, 0.0f);
                    return true;
                }
                if (Child.Is(Names.Break))
                {
                    AddBreak(Block);
                    return true;
                }
                const FUIBoxStyle& Style = Child.Style.Box;
                if (Style.Display == EUIDisplay::None)
                {
                    return true;
                }
                const bool bInlineLevel = Style.Display == EUIDisplay::Inline || Style.Display == EUIDisplay::InlineBlock || Style.Display == EUIDisplay::InlineFlex || Style.Display == EUIDisplay::InlineTable;
                if (Style.IsOutOfFlow())
                {
                    if (!Block.bMeasuring)
                    {
                        Register(Block, { &Child, OpenStaticPosition(Block, Style.Display == EUIDisplay::Inline || Style.Display == EUIDisplay::InlineBlock) - Block.At, Block.Element });
                    }
                    return true;
                }
                if (Style.Display >= EUIDisplay::TableRow)
                {
                    // Parts of a table without the table have no place of their own.
                    return true;
                }
                FUILayoutOutput Out;
                if (Format(Block, Child, nullptr, false, false, Block.bFitWidth, Out))
                {
                    if (Style.Float != EUIFloat::None)
                    {
                        AddFloat(Block, Child, Out);
                        return true;
                    }
                    if (bInlineLevel)
                    {
                        CloseInline(Block, AddInline(Block, Child, Out.Box, Out.Baseline));
                        return true;
                    }
                    return AddBlockLevel(Block, Child, Out);
                }
                Child.bLayoutDirty = false;
                return bInlineLevel ? FormatInline(Block, Child) : FormatPlainBlock(Block, Child);
            }

            bool FormatPlainBlock(FBlock& Outer, FUIElement& Child)
            {
                if (!CloseLines(Outer))
                {
                    return false;
                }
                const FVector2 Containing = ContainingBlock(Outer, Child.Style.Box.Position).Size;
                FBlock Block;
                Begin(Block, Outer, Child, Outer.bMeasuring, Outer.bFitWidth, nullptr);
                Block.Outer = &Outer;
                Block.Flow = Outer.Flow;
                Block.Box = BuildBox(Child, Containing, EBoxRole::Block);
                HeightLimits(Block, Containing.y);
                Block.At = NextBoxAt(Outer, Block.Box, Child.Style.Box.Clear);
                PlaceInFlow(Outer, Child, Block.At);
                Outer.bAfterBox = true;
                Outer.MarginBefore = Block.Box.Margin[UIBottom];
                FUILayoutOutput Ignored;
                return FormatInside(Block, Child) && CloseBlock(Block, Ignored);
            }

            bool FormatInline(FBlock& Block, FUIElement& Child)
            {
                const int32 Item = AddInline(Block, Child, BuildBox(Child, ContainingBlock(Block, Child.Style.Box.Position).Size, EBoxRole::Inline), 0.0f);
                for (FUIElement* Inner = Child.FirstChild; Inner; Inner = Inner->Next)
                {
                    if (!Inner->bInternal && !FormatChild(Block, *Inner))
                    {
                        return false;
                    }
                }
                CloseInline(Block, Item);
                return true;
            }

            static void PlaceInFlow(FBlock& Block, FUIElement& Child, FVector2 At)
            {
                if (!Block.bMeasuring)
                {
                    PlaceOffset(Child, At - Block.At, Block.Element);
                    if (Child.Style.Box.Position == EUIPosition::Relative)
                    {
                        Block.Relative.AddUnique(&Child);
                    }
                }
            }

            bool AddBlockLevel(FBlock& Block, FUIElement& Child, const FUILayoutOutput& Out)
            {
                if (!CloseLines(Block))
                {
                    return false;
                }
                const FVector2 At = NextBoxAt(Block, Out.Box, EUIClear::Both);
                PlaceInFlow(Block, Child, At);
                Block.bAfterBox = true;
                Block.MarginBefore = Out.Box.Margin[UIBottom];
                if (Block.bFitWidth)
                {
                    Block.WidestChild = Math::Max(Block.WidestChild, Out.FitSize.x + Out.Box.FrameX() + Out.Box.MarginX());
                }
                if (Out.bLastLine)
                {
                    Block.bLastLine = true;
                    Block.LastLine = At.y + Out.LastLine;
                }
                return Enclose(Block, At, Out.Box.BorderSize(), FVector2(Out.Box.Margin[UIRight], Out.Box.Margin[UIBottom]), Out.Overflow);
            }

            bool Enclose(FBlock& Block, FVector2 At, FVector2 BorderSize, FVector2 MarginEnd, FVector2 Overflow)
            {
                At -= Block.Box.ContentOffset() + Block.At;
                Block.Cursor = At.y + BorderSize.y + MarginEnd.y;
                Block.InnerSize = LargerOf(Block.InnerSize, At + Overflow);
                Block.InnerMarginSize = LargerOf(Block.InnerMarginSize, At + BorderSize + MarginEnd);
                const FVector2 Size = LargerOf(FVector2(Block.Box.Content.x, Block.Cursor), Block.InnerSize);
                return CatchOverflow(Block, Size, Block.InnerMarginSize, Block.Box, Block.MostHeight);
            }

            bool CloseBlock(FBlock& Block, FUILayoutOutput& Out)
            {
                if (!CloseLines(Block))
                {
                    return false;
                }
                const FVector2 Corner = Block.At + Block.Box.ContentOffset();
                if (Block.Box.Content.y < 0.0f)
                {
                    float Height = Block.Cursor;
                    if (!Block.Outer)
                    {
                        Height = Math::Max(Height, Block.Flow->Floats.MarginEnd.y - Corner.y) + Block.Scrollbar.y;
                    }
                    Block.Box.Content.y = KeepWithin(Height, Block.LeastHeight, Block.MostHeight);
                }
                FVector2 Inner = LargerOf(Block.InnerSize, Block.Flow->Floats.OverflowEnd - Corner);
                Inner.y = Math::Max(Inner.y, Block.Cursor);
                if (!SubmitBox(Block, Inner, Block.InnerMarginSize, Block.Box, Block.MostHeight, Out.Overflow))
                {
                    return false;
                }
                if (Block.bFitWidth)
                {
                    Out.FitSize.x = BlockFitWidth(Block);
                }
                if (FBlock* Outer = Block.Outer)
                {
                    if (Block.bFitWidth)
                    {
                        Outer->WidestChild = Math::Max(Outer->WidestChild, Out.FitSize.x + Block.Box.FrameX() + Block.Box.MarginX());
                    }
                    if (Block.bLastLine)
                    {
                        Outer->bLastLine = true;
                        Outer->LastLine = Block.LastLine;
                    }
                    if (!Enclose(*Outer, Block.At, Block.Box.BorderSize(), FVector2(Block.Box.Margin[UIRight], Block.Box.Margin[UIBottom]), Out.Overflow))
                    {
                        return false;
                    }
                }
                ClosePositioned(Block);
                Out.Box = Block.Box;
                Out.bLastLine = Block.bLastLine;
                Out.LastLine = Block.LastLine;
                if (Block.Element->Style.Box.Display == EUIDisplay::InlineBlock && !Block.bScrolls && Block.bLastLine)
                {
                    Out.Baseline = Block.At.y + Block.Box.BorderSize().y + Block.Box.Margin[UIBottom] - Block.LastLine;
                }
                if (!Block.bMeasuring)
                {
                    Block.Element->Baseline = Out.Baseline;
                    if (Block.Element->Control)
                    {
                        Block.Element->Control->OnLayout();
                    }
                }
                return true;
            }

            float BlockFitWidth(const FBlock& Block) const
            {
                const FUIBoxStyle& Style = Block.Element->Style.Box;
                float Width = Style.Width.IsPx() ? Block.Box.Content.x : Block.WidestChild;
                if (!Block.Outer)
                {
                    const float Left = Block.Box.ContentOffset().x;
                    Width += Block.Flow->Floats.FitWidth(Left, Left + Block.Box.Content.x);
                }
                float Least;
                float Most;
                Limits(Style, Block.Box, FVector2(0.0f, 0.0f), true, Least, Most);
                return KeepWithin(Width, Least, Most);
            }

            static FVector2 NextBoxAt(const FBlock& Block) { return Block.At + Block.Box.ContentOffset() + FVector2(0.0f, Block.Cursor); }

            FVector2 NextBoxAt(const FBlock& Block, const FUIBox& Box, EUIClear Clear) const
            {
                const float Top = Box.Margin[UITop];
                FVector2 At = NextBoxAt(Block) + FVector2(Box.Margin[UILeft], Top);
                const float Cleared = Block.Flow->Floats.ClearedCursor(At.y, Clear) - At.y;
                if (Cleared > 0.0f)
                {
                    At.y += Cleared;
                }
                else if (Block.bAfterBox && (Top < 0.0f) == (Block.MarginBefore < 0.0f))
                {
                    At.y += (Top < 0.0f ? Math::Min(Top, Block.MarginBefore) : Math::Max(Top, Block.MarginBefore)) - Top - Block.MarginBefore;
                }
                return At;
            }

            FVector2 OpenStaticPosition(const FBlock& Block, bool bInlineLevel) const
            {
                FVector2 At = NextBoxAt(Block);
                if (Block.bLinesOpen)
                {
                    At.y += Block.Lines.Cursor;
                    if (Block.Lines.bLineOpen)
                    {
                        (bInlineLevel ? At.x : At.y) += bInlineLevel ? Block.Lines.Line.Cursor : Block.Lines.LineHeight;
                    }
                }
                return At;
            }

            // Floats

            FVector2 NextSpot(const FBlock& Block, float Cursor, FVector2 Size, bool bNoWrap, bool bToRight, float& OutWidth) const
            {
                const float Left = Block.At.x + Block.Box.ContentOffset().x;
                const float Right = Left + Block.Box.Content.x - Block.Scrollbar.x;
                if (Block.Flow->Floats.IsEmpty())
                {
                    OutWidth = Right - Left;
                    return FVector2(bToRight ? Right - Size.x : Left, Cursor);
                }
                return Block.Flow->Floats.NextSpot(Left, Right, Cursor, Size, bNoWrap, bToRight, OutWidth);
            }

            FVector2 NextFloatSpot(const FBlock& Block, float Cursor, FVector2 Size, const FUIBoxStyle& Style, float& OutWidth) const
            {
                for (const auto& Side : Block.Flow->Floats.Sides)
                {
                    Cursor = Side.IsEmpty() ? Cursor : Math::Max(Cursor, Side.Last().Offset.y);
                }
                return NextSpot(Block, Block.Flow->Floats.ClearedCursor(Cursor, Style.Clear), Size, false, Style.Float == EUIFloat::Right, OutWidth);
            }

            void AddFloat(FBlock& Block, FUIElement& Child, const FUILayoutOutput& Out)
            {
                bool bPlaced = false;
                if (Block.bLinesOpen)
                {
                    FLines& Lines = Block.Lines;
                    if (Block.QueuedFloats.IsEmpty() && Lines.bLineOpen)
                    {
                        const float Top = Lines.At.y + Lines.Cursor;
                        const FVector2 Size = Out.Box.MarginSize();
                        float Width = 0.0f;
                        const FVector2 At = NextFloatSpot(Block, Top, Size, Child.Style.Box, Width);
                        if (At.y < Top + Lines.Line.LeastHeight && Size.x + Lines.Line.Cursor <= Width)
                        {
                            PlaceFloat(Block, Child, Out.Box, Out.Overflow, Top);
                            PlaceLine(Block, Lines.Line, 0.0f, Lines.LineHeight);
                            bPlaced = true;
                        }
                    }
                    if (!bPlaced)
                    {
                        Block.QueuedFloats.Add({ &Child, Out.Box, Out.Overflow });
                    }
                }
                else
                {
                    PlaceFloat(Block, Child, Out.Box, Out.Overflow, NextBoxAt(Block).y);
                }
                if (Child.Style.Box.Position == EUIPosition::Relative && !Block.bMeasuring)
                {
                    Block.Relative.AddUnique(&Child);
                }
            }

            void PlaceFloat(FBlock& Block, FUIElement& Child, const FUIBox& Box, FVector2 Overflow, float Top)
            {
                float Ignored = 0.0f;
                const FVector2 MarginAt = NextFloatSpot(Block, Top, Box.MarginSize(), Child.Style.Box, Ignored);
                const FVector2 BorderAt = MarginAt + FVector2(Box.Margin[UILeft], Box.Margin[UITop]);
                Block.Flow->Floats.Place(Child.Style.Box.Float, MarginAt, Box.MarginSize(), BorderAt, LargerOf(Box.BorderSize(), Overflow));
                if (!Block.bMeasuring)
                {
                    PlaceOffset(Child, BorderAt - Block.At, Block.Element);
                }
            }

            void PlaceQueuedFloats(FBlock& Block, float Top)
            {
                for (const FQueuedFloat& Entry : Block.QueuedFloats)
                {
                    PlaceFloat(Block, *Entry.Element, Entry.Box, Entry.Overflow, Top);
                }
                Block.QueuedFloats.Reset();
            }

            // Lines

            static const FUIElement& FontOwner(const FUIElement& Element) { return Element.bText && Element.Parent ? *Element.Parent : Element; }

            static void Strut(const FUIElement& Element, float& Above, float& Below)
            {
                const FUIElement& Owner = FontOwner(Element);
                const float Ascent = Owner.Font ? Owner.Font->Ascent : 0.0f;
                const float Descent = Owner.Font ? Owner.Font->Descent : 0.0f;
                const float Height = Owner.Style.Font.LineHeight;
                Above = Ascent + 0.5f * (Height - (Ascent + Descent));
                Below = Height - Above;
            }

            void OpenLines(FBlock& Block)
            {
                if (Block.bLinesOpen)
                {
                    return;
                }
                const FUIElement& Owner = FontOwner(*Block.Element);
                Block.bLinesOpen = true;
                Block.bAfterBox = false;
                Block.Lines = FLines();
                FLines& Lines = Block.Lines;
                Lines.At = NextBoxAt(Block);
                Lines.Width = Block.Box.Content.x - Block.Scrollbar.x;
                Lines.LineHeight = Owner.Style.Font.LineHeight;
                Lines.bWrap = Owner.Style.Font.WhiteSpace != EUIWhiteSpace::Nowrap;
                Lines.Align = Owner.Style.Font.Align;
                Strut(*Block.Element, Lines.Above, Lines.Below);
                if (Block.bInterrupted)
                {
                    Block.bInterrupted = false;
                    Lines.bLineOpen = true;
                    Lines.Line = std::move(Block.Interrupted);
                }
            }

            void PlaceLine(FBlock& Block, FLineBox& Line, float LeastWidth, float LeastHeight)
            {
                const FVector2 Size(Math::Max(LeastWidth, Line.Cursor), Math::Max(LeastHeight, Line.LeastHeight));
                float Width = 0.0f;
                Line.At = NextSpot(Block, Block.Lines.At.y + Block.Lines.Cursor, Size, !Block.Lines.bWrap, false, Width);
                Line.Width = Math::Max(Width, 0.0f);
                Line.LeastHeight = Size.y;
            }

            static void AlignItem(FInlineItem& Item, const FUIElement& Around)
            {
                const FUIBoxStyle& Style = Item.Element->Style.Box;
                Item.Align = Style.VerticalAlign;
                const FUIFont* Font = FontOwner(Around).Font;
                float Outer = 0.0f;
                float Self = 0.0f;
                switch (Style.VerticalAlign)
                {
                case EUIVerticalAlign::Length:     Outer = -Style.VerticalAlignLength; break;
                case EUIVerticalAlign::Sub:        Outer = Font ? float(Font->Size) / 5.0f : 0.0f; break;
                case EUIVerticalAlign::Super:      Outer = Font ? float(Font->Size) / -3.0f : 0.0f; break;
                case EUIVerticalAlign::TextTop:    Outer = Font ? -Font->Ascent : 0.0f; Self = Item.Above; break;
                case EUIVerticalAlign::TextBottom: Outer = Font ? Font->Descent : 0.0f; Self = -Item.Below; break;
                case EUIVerticalAlign::Middle:     Outer = Font ? -0.5f * Font->XHeight : 0.0f; Self = 0.5f * (Item.Above - Item.Below); break;
                default: break;
                }
                Item.Lowered = Outer + Self;
            }

            int32 AddInline(FBlock& Block, FUIElement& Element, const FUIBox& Box, float Baseline)
            {
                OpenLines(Block);
                FLines& Lines = Block.Lines;
                FFlow& Flow = *Block.Flow;
                const int32 Around = Lines.bLineOpen && Lines.Line.OpenLeaf >= 0 ? Lines.Line.Pieces[Lines.Line.OpenLeaf].Item : -1;
                const FUIElement& AroundElement = Around >= 0 ? *Flow.Items[Around].Element : *Block.Element;
                const int32 Index = Flow.Items.Num();
                Flow.Items.AddDefaultedGetRef();
                FInlineItem& Item = Flow.Items[Index];
                Item.Element = &Element;
                Item.Box = Box;
                if (Element.bText)
                {
                    Item.Kind = EInline::Text;
                    if (!Block.bMeasuring)
                    {
                        Element.Lines.Reset();
                        Element.bPaintDirty = true;
                    }
                }
                else if (Box.Content.x >= 0.0f)
                {
                    Item.Kind = EInline::Atomic;
                    Item.Below = Baseline;
                    Item.Above = Box.MarginSize().y - Baseline;
                    AlignItem(Item, AroundElement);
                }
                else
                {
                    Item.Kind = EInline::Box;
                    const FUIFont* Font = Element.Font;
                    const float Height = Font ? 1.2f * float(Font->Size) : 0.0f;
                    Item.Box.Content = FVector2(-1.0f, Height);
                    Strut(Element, Item.Above, Item.Below);
                    AlignItem(Item, AroundElement);
                    Item.SpacingLeft = Box.Margin[UILeft] + Box.Border[UILeft] + Box.Padding[UILeft];
                    Item.SpacingRight = Box.Margin[UIRight] + Box.Border[UIRight] + Box.Padding[UIRight];
                    const float Ascent = Font ? Font->Ascent : 0.0f;
                    const float Descent = Font ? Font->Descent : 0.0f;
                    Item.BaselineToBorder = Ascent + 0.5f * (Height - (Ascent + Descent)) + Box.Border[UITop] + Box.Padding[UITop];
                }
                if (Element.Style.Box.Position == EUIPosition::Relative && !Element.bText && !Block.bMeasuring)
                {
                    Block.Relative.AddUnique(&Element);
                }

                const float LeastHeight = Math::Max(Lines.LineHeight, Box.Content.y >= 0.0f ? Box.MarginSize().y : 0.0f);
                int32 From = 0;
                float NextWidth = 0.0f;
                while (true)
                {
                    if (!Lines.bLineOpen)
                    {
                        Lines.bLineOpen = true;
                        Lines.Line = FLineBox();
                    }
                    PlaceLine(Block, Lines.Line, NextWidth, LeastHeight);
                    const bool bNarrowed = Lines.Line.Width + kScrollTolerance < Lines.Width && NextWidth < Lines.Width;
                    if (!AddToLine(Block, Index, Lines.bWrap, bNarrowed || Lines.Line.bHasContent, From))
                    {
                        return Index;
                    }
                    NextWidth = Lines.Line.bHasContent ? 0.0f : Lines.Line.Width + 1.0f;
                    CloseLine(Block, false, false);
                }
            }

            template<typename F>
            static void ForEachOpen(FLineBox& Line, F&& Function)
            {
                for (int32 Index = Line.OpenLeaf; Index >= 0; Index = Line.Pieces[Index].Parent)
                {
                    Function(Line.Pieces[Index]);
                }
            }

            static int32 AlignedRootOf(const FLineBox& Line, int32 Index)
            {
                while (Index >= 0 && !IsStretchedLater(Line.Pieces[Index].Align))
                {
                    Index = Line.Pieces[Index].Parent;
                }
                return Index;
            }

            // Returns whether the item, or the rest of it from From on, has to continue on another line.
            bool AddToLine(FBlock& Block, int32 Index, bool bWrap, bool bMayWrapAll, int32& From)
            {
                FFlow& Flow = *Block.Flow;
                FLineBox& Line = Block.Lines.Line;
                FInlineItem& Item = Flow.Items[Index];
                float OpenRight = 0.0f;
                ForEachOpen(Line, [&](const FPiece& Open) { OpenRight += Flow.Items[Open.Item].SpacingRight; });
                const float At = Line.Cursor + Line.OpenLeft;
                float Room = kUnlimited;
                if (bWrap)
                {
                    Room = Math::Ceil(Line.Width - At);
                    if (Room < 0.0f)
                    {
                        if (bMayWrapAll)
                        {
                            return true;
                        }
                        Room = 0.0f;
                    }
                }

                FPiece Piece;
                Piece.Item = Index;
                Piece.Kind = Item.Kind;
                Piece.Align = Item.Align;
                Piece.At.x = At;
                Piece.Parent = Line.OpenLeaf;
                bool bContinues = false;
                const bool bMayLeaveOut = bWrap && bMayWrapAll;
                switch (Item.Kind)
                {
                case EInline::Text:
                {
                    const FUIElement& Owner = FontOwner(*Item.Element);
                    if (Owner.Font)
                    {
                        const FUILineBreaker Breaker(Item.Element->Text, Owner.Style.Font, *Owner.Font);
                        const bool bAll = Breaker.Build(From, Room, OpenRight, !Line.bHasContent, bMayLeaveOut, Scratch);
                        if (!bAll && Scratch.Text.IsEmpty())
                        {
                            return true;
                        }
                        Piece.Width = float(Scratch.Width);
                        bContinues = !bAll && From + Scratch.Length != 0;
                        From = bAll ? 0 : From + Scratch.Length;
                        if (!Block.bMeasuring)
                        {
                            Piece.Text = Flow.Texts.Num();
                            Flow.Texts.Add(Scratch.Text);
                        }
                    }
                    else
                    {
                        Piece.Width = 0.0f;
                    }
                    break;
                }
                case EInline::Atomic:
                    Piece.Width = Item.Box.MarginSize().x;
                    if (bMayLeaveOut && Piece.Width + OpenRight > Room)
                    {
                        return true;
                    }
                    break;
                case EInline::Box:
                    if (bMayLeaveOut && OpenRight > Room + Item.SpacingLeft)
                    {
                        return true;
                    }
                    break;
                }
                Piece.Ordinal = Item.Pieces++;
                const int32 PieceIndex = Line.Pieces.Num();
                Line.Pieces.Add(Piece);
                Line.Pieces[PieceIndex].AlignedRoot = AlignedRootOf(Line, PieceIndex);
                if (Item.Kind == EInline::Box)
                {
                    Line.OpenLeaf = PieceIndex;
                    Line.OpenLeft += Item.SpacingLeft;
                    return false;
                }
                Line.Cursor = At + Piece.Width;
                Line.OpenLeft = 0.0f;
                ForEachOpen(Line, [](FPiece& Open) { Open.bHasContent = true; });
                Line.bHasContent = true;
                return bContinues;
            }

            static void ClosePiece(FLineBox& Line, FPiece& Piece, const FInlineItem& Item, float RightEdge)
            {
                Piece.End = Line.Pieces.Num();
                Piece.Width = Math::Max(RightEdge - Piece.At.x - (Piece.bSplitLeft ? 0.0f : Item.SpacingLeft), 0.0f);
            }

            void CloseInline(FBlock& Block, int32 Index)
            {
                if (Block.Flow->Items[Index].Kind != EInline::Box)
                {
                    return;
                }
                OpenLines(Block);
                FLineBox& Line = Block.Lines.Line;
                if (!Block.Lines.bLineOpen || Line.OpenLeaf < 0 || Line.Pieces[Line.OpenLeaf].Item != Index)
                {
                    return;
                }
                Line.Cursor += Line.OpenLeft;
                Line.OpenLeft = 0.0f;
                FPiece& Piece = Line.Pieces[Line.OpenLeaf];
                ClosePiece(Line, Piece, Block.Flow->Items[Index], Line.Cursor);
                Line.Cursor += Block.Flow->Items[Index].SpacingRight;
                Line.OpenLeaf = Piece.Parent;
            }

            void AddBreak(FBlock& Block)
            {
                if (Block.bLinesOpen && Block.Lines.bLineOpen)
                {
                    CloseLine(Block, true, false);
                }
                else
                {
                    (Block.bLinesOpen ? Block.Lines.Cursor : Block.Cursor) += FontOwner(*Block.Element).Style.Font.LineHeight;
                }
            }

            // Moves every inline box that is still open to a new line, returning false when there is none.
            static bool SplitLine(FFlow& Flow, FLineBox& Line, bool bSplitAll, FLineBox& Out)
            {
                if (Line.OpenLeaf < 0)
                {
                    return false;
                }
                int32 NumOpen = 0;
                ForEachOpen(Line, [&](const FPiece&) { ++NumOpen; });
                Line.Cursor += Line.OpenLeft;
                Line.OpenLeft = 0.0f;
                Out = FLineBox();
                Out.Pieces.SetNum(NumOpen);
                int32 Index = NumOpen;
                ForEachOpen(Line, [&](FPiece& Old)
                {
                    --Index;
                    FPiece& New = Out.Pieces[Index];
                    New = Old;
                    New.At.x = 0.0f;
                    New.Parent = Index - 1;
                    const FInlineItem& Item = Flow.Items[Old.Item];
                    if (Old.bHasContent || bSplitAll)
                    {
                        New.bSplitLeft = true;
                        New.bHasContent = false;
                        New.Ordinal = Flow.Items[Old.Item].Pieces++;
                        ClosePiece(Line, Old, Item, Line.Cursor);
                        Old.bSplitRight = true;
                    }
                    else
                    {
                        const float Left = New.bSplitLeft ? 0.0f : Item.SpacingLeft;
                        Out.OpenLeft += Left;
                        Line.Cursor -= Left;
                    }
                });
                for (int32 Piece = 0; Piece < NumOpen; ++Piece)
                {
                    Out.Pieces[Piece].AlignedRoot = AlignedRootOf(Out, Piece);
                }
                Out.OpenLeaf = NumOpen - 1;
                Line.OpenLeaf = -1;
                return true;
            }

            static void AlignSubtree(const FFlow& Flow, FLineBox& Line, int32 Root, int32 End, float& Ascent, float& Descent)
            {
                for (int32 Index = Root + 1; Index < End; ++Index)
                {
                    FPiece& Piece = Line.Pieces[Index];
                    if (Piece.AlignedRoot != Root)
                    {
                        continue;
                    }
                    const FInlineItem& Item = Flow.Items[Piece.Item];
                    Piece.Lowered = (Piece.Parent < 0 ? 0.0f : Line.Pieces[Piece.Parent].Lowered) + Item.Lowered;
                    if (Piece.Kind != EInline::Text)
                    {
                        Ascent = Math::Max(Ascent, Item.Above - Piece.Lowered);
                        Descent = Math::Max(Descent, Item.Below + Piece.Lowered);
                    }
                }
            }

            // Returns the height of the line.
            static float AlignVertically(const FFlow& Flow, FLineBox& Line, float Ascent, float Descent)
            {
                AlignSubtree(Flow, Line, -1, Line.Pieces.Num(), Ascent, Descent);
                for (int32 Index = 0; Index < Line.Pieces.Num(); ++Index)
                {
                    FPiece& Piece = Line.Pieces[Index];
                    if (!IsStretchedLater(Piece.Align))
                    {
                        continue;
                    }
                    Piece.Ascent = Flow.Items[Piece.Item].Above;
                    Piece.Descent = Flow.Items[Piece.Item].Below;
                    if (Piece.Kind == EInline::Box)
                    {
                        AlignSubtree(Flow, Line, Index, Piece.End, Piece.Ascent, Piece.Descent);
                    }
                    const float Height = Piece.Ascent + Piece.Descent;
                    if (Piece.Align == EUIVerticalAlign::Top)
                    {
                        Descent = Math::Max(Descent, Height - Ascent);
                    }
                    else if (Piece.Align == EUIVerticalAlign::Bottom)
                    {
                        Ascent = Math::Max(Ascent, Height - Descent);
                    }
                    else if (const float Extra = 0.5f * (Height - (Ascent + Descent)); Extra > 0.0f)
                    {
                        Ascent += Extra;
                        Descent += Extra;
                    }
                }
                const float LineHeight = Ascent + Descent;
                Line.Above = Ascent;
                for (FPiece& Piece : Line.Pieces)
                {
                    switch (Piece.Align)
                    {
                    case EUIVerticalAlign::Top:    Piece.At.y = Piece.Ascent; break;
                    case EUIVerticalAlign::Bottom: Piece.At.y = LineHeight - Piece.Descent; break;
                    case EUIVerticalAlign::Center: Piece.At.y = 0.5f * (Piece.Ascent - Piece.Descent + LineHeight); break;
                    default: Piece.At.y = (Piece.AlignedRoot < 0 ? Ascent : Line.Pieces[Piece.AlignedRoot].At.y) + Piece.Lowered; break;
                    }
                }
                return LineHeight;
            }

            void CloseLine(FBlock& Block, bool bSplitAll, bool bKeepForLater)
            {
                FLines& Lines = Block.Lines;
                if (!Lines.bLineOpen)
                {
                    return;
                }
                FFlow& Flow = *Block.Flow;
                FLineBox& Line = Lines.Line;
                FLineBox Rest;
                const bool bRest = SplitLine(Flow, Line, bSplitAll, Rest);
                const float Height = AlignVertically(Flow, Line, Lines.Above, Lines.Below);
                if (Height > Line.LeastHeight)
                {
                    PlaceLine(Block, Line, 0.0f, Height);
                }
                float Shift = 0.0f;
                if (Line.Cursor < Line.Width && (Lines.Align == EUITextAlign::Center || Lines.Align == EUITextAlign::Right))
                {
                    Shift = (Line.Width - Line.Cursor) * (Lines.Align == EUITextAlign::Center ? 0.5f : 1.0f);
                }
                bool bCollapses = true;
                for (const FPiece& Piece : Line.Pieces)
                {
                    const FInlineItem& Item = Flow.Items[Piece.Item];
                    const bool bSpaced = Piece.Kind == EInline::Box && Piece.End > 0
                        && ((!Piece.bSplitLeft && Item.SpacingLeft != 0.0f) || (!Piece.bSplitRight && Item.SpacingRight != 0.0f));
                    bCollapses &= !(Piece.Width > 0.0f || Piece.Kind == EInline::Atomic || bSpaced);
                    if (!Block.bMeasuring && (Piece.Kind != EInline::Box || Piece.End != 0))
                    {
                        SubmitPiece(Block, Piece, Line.At - Block.At + Piece.At + FVector2(Shift, 0.0f));
                    }
                }
                if (!bCollapses)
                {
                    Lines.Cursor = Line.At.y - Lines.At.y + Height;
                }
                Lines.Widest = Math::Max(Lines.Widest, Line.Cursor);
                Lines.Reach = Math::Max(Lines.Reach, Line.At.x - Lines.At.x + Line.Cursor + Shift);
                Block.bLastLine = true;
                Block.LastLine = Line.At.y + Line.Above;
                PlaceQueuedFloats(Block, Lines.At.y + Lines.Cursor);
                Lines.bLineOpen = false;
                if (bRest && bKeepForLater)
                {
                    Block.bInterrupted = true;
                    Block.Interrupted = std::move(Rest);
                }
                else if (bRest)
                {
                    Lines.bLineOpen = true;
                    Lines.Line = std::move(Rest);
                }
            }

            void SubmitPiece(FBlock& Block, const FPiece& Piece, FVector2 At)
            {
                FInlineItem& Item = Block.Flow->Items[Piece.Item];
                FUIElement& Element = *Item.Element;
                switch (Piece.Kind)
                {
                case EInline::Text:
                {
                    // A run laid out as a box of its own keeps the place that box is given.
                    const bool bOwnBlock = Block.Element == &Element;
                    if (Piece.Ordinal == 0)
                    {
                        Item.FirstAt = bOwnBlock ? FVector2(0.0f, 0.0f) : At;
                        if (!bOwnBlock)
                        {
                            PlaceOffset(Element, At, Block.Element);
                        }
                    }
                    if (Piece.Text >= 0)
                    {
                        Element.Lines.Add({ std::move(Block.Flow->Texts[Piece.Text]), At - Item.FirstAt, Piece.Width });
                    }
                    break;
                }
                case EInline::Atomic:
                    PlaceOffset(Element, FVector2(At.x + Item.Box.Margin[UILeft], At.y - Item.Above + Item.Box.Margin[UITop]), Block.Element);
                    break;
                case EInline::Box:
                {
                    FUIBox Box = Item.Box;
                    Box.Content.x = Piece.Width;
                    if (Piece.bSplitLeft)
                    {
                        Box.Padding[UILeft] = Box.Border[UILeft] = Box.Margin[UILeft] = 0.0f;
                    }
                    if (Piece.bSplitRight)
                    {
                        Box.Padding[UIRight] = Box.Border[UIRight] = Box.Margin[UIRight] = 0.0f;
                    }
                    const FVector2 BorderAt = At + FVector2(Box.Margin[UILeft], -Item.BaselineToBorder);
                    if (!Piece.bSplitLeft)
                    {
                        Item.FirstAt = BorderAt;
                        PlaceOffset(Element, BorderAt, Block.Element);
                        PlaceBox(Element, Box);
                        Element.ScrollableSize = Box.PaddingSize();
                    }
                    else
                    {
                        Element.ExtraBoxes.Add({ Box, BorderAt - Item.FirstAt });
                        Element.DirtyPaint();
                    }
                    break;
                }
                }
            }

            bool CloseLines(FBlock& Block)
            {
                if (!Block.bLinesOpen)
                {
                    return true;
                }
                CloseLine(Block, true, true);
                FLines& Lines = Block.Lines;
                PlaceQueuedFloats(Block, Lines.At.y + Lines.Cursor);
                Block.bLinesOpen = false;
                Block.WidestChild = Math::Max(Block.WidestChild, Lines.Widest);
                const float Height = Math::Max(Lines.Cursor, 0.0f);
                return Enclose(Block, Lines.At, FVector2(0.0f, Height), FVector2(0.0f, 0.0f), FVector2(Math::Floor(Lines.Reach), Height));
            }

            // Flex

            void FormatFlex(FContainer& Parent, FUIElement& Element, const FUIBox* Given, FVector2 Containing, bool bMeasuring, bool bFitWidth, FUIFormattingCache& Cache, FUILayoutOutput& Out)
            {
                FContainer Flex;
                Begin(Flex, Parent, Element, bMeasuring, false, &Cache);
                Flex.Box = Given ? *Given : BuildBox(Element, Containing, EBoxRole::Block);
                ResetScrollbars(Flex);
                FVector2 Least;
                FVector2 Most;
                Limits(Element.Style.Box, Flex.Box, Containing, true, Least.x, Most.x);
                Limits(Element.Style.Box, Flex.Box, Containing, false, Least.y, Most.y);
                const FVector2 Content = Flex.Box.Content;
                const bool bAutoHeight = Content.y < 0.0f;
                for (int32 Attempt = 0; Attempt < kScrollbarAttempts; ++Attempt)
                {
                    FVector2 Room = LargerOf(Content - Flex.Scrollbar, FVector2(0.0f, 0.0f));
                    FVector2 ForItems = Room;
                    if (bAutoHeight)
                    {
                        Room.y = -1.0f;
                        ForItems.y = Containing.y;
                    }
                    FFlexResult Result;
                    ArrangeFlex(Flex, Room, ForItems, Least, Most, Result);
                    const float ScrollbarBefore = Flex.Scrollbar.y;
                    if (bAutoHeight && !CatchOverflow(Flex, Result.Visible, Result.Scrollable, Flex.Box, Most.y))
                    {
                        continue;
                    }
                    FUIBox Box = Flex.Box;
                    Box.Content = Content;
                    if (bAutoHeight)
                    {
                        Box.Content.y = Result.Size.y + ScrollbarBefore;
                    }
                    if (!SubmitBox(Flex, Result.Visible, Result.Scrollable, Box, -1.0f, Out.Overflow))
                    {
                        continue;
                    }
                    Flex.Box = Box;
                    Out.Box = Box;
                    Out.bLastLine = false;
                    Out.Baseline = Box.BorderSize().y + Box.Margin[UIBottom] - Result.Baseline;
                    break;
                }
                ClosePositioned(Flex);
                if (bFitWidth)
                {
                    Out.FitSize.x = Element.Style.Box.Width.IsPx() ? Flex.Box.Content.x : FlexContentSize(Element, Cache).x;
                }
                if (!bMeasuring)
                {
                    Element.Baseline = Out.Baseline;
                    if (Element.Control)
                    {
                        Element.Control->OnLayout();
                    }
                }
            }

            FVector2 FlexContentSize(FUIElement& Element, FUIFormattingCache& Cache)
            {
                FUILayoutInput Input;
                Input.Kind = FUILayoutInput::EKind::ContentSize;
                if (const FUILayoutOutput* Known = Find(Cache, Input, true))
                {
                    return Known->FitSize;
                }
                FContainer Surrounding;
                Surrounding.Box.Content = FVector2(kPlentyOfRoom, kPlentyOfRoom);
                Surrounding.bMeasuring = true;
                FContainer Flex;
                Begin(Flex, Surrounding, Element, true, false, nullptr);
                Flex.Box = FUIBox();
                FFlexResult Result;
                ArrangeFlex(Flex, FVector2(-1.0f, -1.0f), Surrounding.Box.Content, FVector2(0.0f, 0.0f), FVector2(kUnlimited, kUnlimited), Result);
                FUILayoutOutput Out;
                Out.FitSize = Result.Size;
                Remember(Cache, Input, Out, true);
                return Result.Size;
            }

            struct FFlexResult
            {
                FVector2 Size{ 0.0f, 0.0f };
                FVector2 Visible{ 0.0f, 0.0f };
                FVector2 Scrollable{ 0.0f, 0.0f };
                float    Baseline = 0.0f;
            };

            static FFlexSide SideOf(const FUIBoxStyle& Style, bool bHorizontal, float Base, bool bReverse)
            {
                const FAxis Axis = AxisOf(Style, bHorizontal);
                FFlexSide Side;
                Side.bAutoMarginA = Axis.MarginA.IsAuto();
                Side.bAutoMarginB = Axis.MarginB.IsAuto();
                Side.bAutoSize = Axis.Size.IsAuto();
                Side.MarginA = Axis.MarginA.Resolve(Base);
                Side.MarginB = Axis.MarginB.Resolve(Base);
                const float FrameA = Math::Max(0.0f, Axis.PaddingA.Resolve(Base)) + Math::Max(0.0f, Axis.BorderA);
                const float FrameB = Math::Max(0.0f, Axis.PaddingB.Resolve(Base)) + Math::Max(0.0f, Axis.BorderB);
                Side.Edges = FrameA + FrameB + Side.MarginA + Side.MarginB;
                Side.EdgesA = bReverse ? FrameB + Side.MarginB : FrameA + Side.MarginA;
                Side.Least = Axis.Least.Resolve(Base);
                Side.Most = Axis.Most.Resolve(Base);
                if (Style.BoxSizing == EUIBoxSizing::BorderBox)
                {
                    Side.Least = Math::Max(0.0f, Side.Least - FrameA - FrameB);
                    Side.Most = WithoutFrame(Side.Most, FrameA + FrameB);
                }
                if (bReverse)
                {
                    std::swap(Side.bAutoMarginA, Side.bAutoMarginB);
                    std::swap(Side.MarginA, Side.MarginB);
                }
                return Side;
            }

            void GatherFlexItems(FContainer& Flex, FVector2 Room, FVector2 ForItems, bool bRow, bool bReverse, bool bWrapReverse, TVector<FFlexItem, 8>& Items)
            {
                FUIElement& Element = *Flex.Element;
                const float MainRoom = Math::Max(bRow ? Room.x : Room.y, 0.0f);
                const float CrossRoom = Math::Max(bRow ? Room.y : Room.x, 0.0f);
                for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
                {
                    const FUIBoxStyle& Style = Child->Style.Box;
                    if (Child->bInternal || (!Child->bText && Style.Display == EUIDisplay::None))
                    {
                        continue;
                    }
                    if (Style.IsOutOfFlow())
                    {
                        if (!Flex.bMeasuring)
                        {
                            Register(Flex, { Child, FVector2(0.0f, 0.0f), &Element });
                        }
                        continue;
                    }
                    if (Style.Position == EUIPosition::Relative && !Flex.bMeasuring)
                    {
                        Flex.Relative.AddUnique(Child);
                    }
                    FFlexItem& Item = Items.AddDefaultedGetRef();
                    Item.Element = Child;
                    Item.Box = BuildBox(*Child, ForItems, EBoxRole::Unaligned);
                    Item.Main = SideOf(Style, bRow, MainRoom, bReverse);
                    Item.Cross = SideOf(Style, !bRow, CrossRoom, bWrapReverse);
                    Item.Shrink = Style.FlexShrink;
                    Item.Grow = Style.FlexGrow;
                    Item.Align = Style.bAlignSelfAuto ? Element.Style.Box.AlignItems : Style.AlignSelf;

                    const float Frame = Item.Main.Edges - (Item.Main.MarginA + Item.Main.MarginB);
                    const float Own = bRow ? Item.Box.Content.x : Item.Box.Content.y;
                    const FUILength& Wanted = !Style.FlexBasis.IsAuto() ? Style.FlexBasis : bRow ? Style.Width : Style.Height;
                    if (!Wanted.IsAuto())
                    {
                        Item.InnerBase = Wanted.Resolve(MainRoom) - (Style.BoxSizing == EUIBoxSizing::BorderBox ? Frame : 0.0f);
                    }
                    else if (Own >= 0.0f)
                    {
                        Item.InnerBase = Own;
                    }
                    else if (bRow)
                    {
                        Item.InnerBase = FitWidth(*Child, ForItems);
                    }
                    else
                    {
                        FUIBox Box = Item.Box;
                        if (Box.Content.x < 0.0f && Room.x >= 0.0f)
                        {
                            Box.Content.x = Room.x - Item.Cross.Edges;
                        }
                        FUILayoutOutput Out;
                        Format(Flex, *Child, Box.Content.x >= 0.0f ? &Box : nullptr, true, true, false, Out);
                        Item.InnerBase = Out.Box.Content.y;
                        if (Item.Main.Least == 0.0f && !Style.IsScrollContainer())
                        {
                            Item.Main.Least = Math::Min(Item.InnerBase, Item.Main.Most);
                        }
                    }
                    Item.Wanted = KeepWithin(Item.InnerBase, Item.Main.Least, Item.Main.Most) + Item.Main.Edges;
                    Item.Base = Item.InnerBase + Item.Main.Edges;
                }
            }

            static void ResolveFlexible(FFlexLine& Line, float MainSize)
            {
                const bool bGrow = MainSize - Line.Wanted > 0.0f;
                const auto Factor = [&](const FFlexItem& Item) { return bGrow ? Item.Grow : Item.Shrink; };
                for (FFlexItem& Item : Line.Items)
                {
                    Item.MainSize = Item.Base;
                    if (Factor(Item) == 0.0f || (bGrow ? Item.Base > Item.Wanted : Item.Base < Item.Wanted))
                    {
                        Item.bFrozen = true;
                        Item.MainSize = Item.Wanted;
                    }
                }
                const auto FreeSpace = [&] { return MainSize - SumOf(Line.Items, [](const FFlexItem& Item) { return Item.bFrozen ? Item.MainSize : Item.Base; }); };
                const float FreeAtFirst = FreeSpace();
                while (!Algo::AllOf(Line.Items, [](const FFlexItem& Item) { return Item.bFrozen; }))
                {
                    float Free = FreeSpace();
                    const float Factors = SumOf(Line.Items, [&](const FFlexItem& Item) { return Item.bFrozen ? 0.0f : Factor(Item); });
                    if (Factors < 1.0f && Math::Abs(FreeAtFirst * Factors) < Math::Abs(Free))
                    {
                        Free = FreeAtFirst * Factors;
                    }
                    const float Scaled = SumOf(Line.Items, [](const FFlexItem& Item) { return Item.bFrozen ? 0.0f : Item.Shrink * Item.InnerBase; });
                    float Violations = 0.0f;
                    for (FFlexItem& Item : Line.Items)
                    {
                        if (Item.bFrozen)
                        {
                            continue;
                        }
                        if (Free != 0.0f)
                        {
                            Item.MainSize = bGrow ? Item.Base + Item.Grow / Factors * Free : Item.Base - Item.Shrink * Item.InnerBase / (Scaled == 0.0f ? 1.0f : Scaled) * Math::Abs(Free);
                        }
                        const float Kept = KeepWithin(Item.InnerMain(), Item.Main.Least, Item.Main.Most) + Item.Main.Edges;
                        Item.Violation = Kept - Item.MainSize;
                        Item.MainSize = Kept;
                        Violations += Item.Violation;
                    }
                    for (FFlexItem& Item : Line.Items)
                    {
                        Item.bFrozen |= Violations == 0.0f || (Violations > 0.0f ? Item.Violation > 0.0f : Item.Violation < 0.0f);
                    }
                }
            }

            static void PlaceAlongMain(FFlexLine& Line, float MainSize, EUIDistribute Justify, bool bReverse)
            {
                const float Free = MainSize - SumOf(Line.Items, [](const FFlexItem& Item) { return Item.MainSize; });
                if (Free > 0.0f)
                {
                    const float AutoMargins = SumOf(Line.Items, [](const FFlexItem& Item) { return float(Item.Main.bAutoMarginA) + float(Item.Main.bAutoMarginB); });
                    if (AutoMargins > 0.0f)
                    {
                        for (FFlexItem& Item : Line.Items)
                        {
                            Item.SpaceA = Item.Main.bAutoMarginA ? Free / AutoMargins : 0.0f;
                            Item.SpaceB = Item.Main.bAutoMarginB ? Free / AutoMargins : 0.0f;
                        }
                    }
                    else
                    {
                        Distribute(Line.Items, Justify, Free);
                    }
                }
                float Cursor = 0.0f;
                for (FFlexItem& Item : Line.Items)
                {
                    Item.MainAt = bReverse ? MainSize - (Cursor + Item.MainSize + Item.SpaceA - Item.Main.MarginB) : Cursor + Item.Main.MarginA + Item.SpaceA;
                    Cursor += Item.MainSize + Item.SpaceA + Item.SpaceB;
                }
            }

            static void PlaceAcross(FFlexLine& Line, bool bWrapReverse)
            {
                FFlexItem* Lowest = nullptr;
                float LowestDistance = -kUnlimited;
                for (FFlexItem& Item : Line.Items)
                {
                    const float Free = Line.Cross - Item.CrossSize;
                    Item.CrossAt = Item.Cross.MarginA;
                    const int32 AutoMargins = int32(Item.Cross.bAutoMarginA) + int32(Item.Cross.bAutoMarginB);
                    if (AutoMargins > 0)
                    {
                        Item.CrossAt += Item.Cross.bAutoMarginA ? Math::Max(Free, 0.0f) / float(AutoMargins) : 0.0f;
                    }
                    else if (Item.Align == EUIAlign::FlexEnd)
                    {
                        Item.CrossAt += Free;
                    }
                    else if (Item.Align == EUIAlign::Center)
                    {
                        Item.CrossAt += 0.5f * Free;
                    }
                    else if (Item.Align == EUIAlign::Baseline)
                    {
                        Item.BaselineTop = (bWrapReverse ? Item.Cross.Edges - Item.Cross.EdgesA : Item.Cross.EdgesA) + 0.5f * FontOwner(*Item.Element).Style.Font.LineHeight;
                        const float Distance = bWrapReverse ? Item.CrossSize - Item.BaselineTop : Item.BaselineTop;
                        if (Distance > LowestDistance)
                        {
                            Lowest = &Item;
                            LowestDistance = Distance;
                        }
                    }
                    if (bWrapReverse)
                    {
                        Item.CrossAt = Free + Item.Cross.MarginA + Item.Cross.MarginB - Item.CrossAt;
                    }
                }
                if (Lowest)
                {
                    const auto MarginTop = [&](const FFlexItem& Item) { return bWrapReverse ? Item.Cross.MarginB : Item.Cross.MarginA; };
                    const float LineBaseline = Lowest->CrossAt - MarginTop(*Lowest) + Lowest->BaselineTop;
                    for (FFlexItem& Item : Line.Items)
                    {
                        if (Item.BaselineTop != -kUnlimited)
                        {
                            Item.CrossAt = LineBaseline - Item.BaselineTop + MarginTop(Item);
                        }
                    }
                }
            }

            void ArrangeFlex(FContainer& Flex, FVector2 Room, FVector2 ForItems, FVector2 Least, FVector2 Most, FFlexResult& Out)
            {
                const FUIBoxStyle& Style = Flex.Element->Style.Box;
                const bool bRow = Style.FlexDirection == EUIFlexDirection::Row || Style.FlexDirection == EUIFlexDirection::RowReverse;
                const bool bReverse = Style.FlexDirection == EUIFlexDirection::RowReverse || Style.FlexDirection == EUIFlexDirection::ColumnReverse;
                const bool bOneLine = Style.FlexWrap == EUIFlexWrap::Nowrap;
                const bool bWrapReverse = Style.FlexWrap == EUIFlexWrap::WrapReverse;
                const float MainRoom = bRow ? Room.x : Room.y;
                const float CrossRoom = bRow ? Room.y : Room.x;
                const float LeastMain = bRow ? Least.x : Least.y;
                const float MostMain = bRow ? Most.x : Most.y;
                const float LeastCross = bRow ? Least.y : Least.x;
                const float MostCross = bRow ? Most.y : Most.x;
                const float MainGap = (bRow ? Style.ColumnGap : Style.RowGap).Resolve(Math::Max(MainRoom, 0.0f));
                const float CrossGap = (bRow ? Style.RowGap : Style.ColumnGap).Resolve(Math::Max(CrossRoom, 0.0f));

                TVector<FFlexItem, 8> Items;
                GatherFlexItems(Flex, Room, ForItems, bRow, bReverse, bWrapReverse, Items);
                if (Items.IsEmpty())
                {
                    return;
                }

                TVector<FFlexLine, 4> Lines;
                const auto AddLine = [&](int32 First, int32 End)
                {
                    FFlexLine& Line = Lines.AddDefaultedGetRef();
                    Line.Items = TSpan<FFlexItem>(Items.GetData() + First, End - First);
                    for (int32 Index = First; MainGap > 0.0f && Index < End - 1; ++Index)
                    {
                        Items[Index].Wanted += MainGap;
                        Items[Index].Base += MainGap;
                        Items[Index].Main.MarginB += MainGap;
                        Items[Index].Main.Edges += MainGap;
                    }
                    Line.Wanted = SumOf(Line.Items, [](const FFlexItem& Item) { return Item.Wanted; });
                };
                if (bOneLine)
                {
                    AddLine(0, Items.Num());
                }
                else
                {
                    const float WrapAt = KeepWithin(MainRoom < 0.0f ? kUnlimited : MainRoom, LeastMain, MostMain);
                    float Cursor = 0.0f;
                    int32 First = 0;
                    for (int32 Index = 0; Index < Items.Num(); ++Index)
                    {
                        const float Wanted = Items[Index].Wanted;
                        Cursor += Wanted;
                        if (Index > First && Cursor > WrapAt)
                        {
                            AddLine(First, Index);
                            First = Index;
                            Cursor = Wanted;
                        }
                        Cursor += MainGap;
                    }
                    AddLine(First, Items.Num());
                }

                float Longest = 0.0f;
                for (const FFlexLine& Line : Lines)
                {
                    Longest = Math::Max(Longest, Line.Wanted);
                }
                const float MainSize = KeepWithin(MainRoom >= 0.0f ? MainRoom : Longest, LeastMain, MostMain);
                for (FFlexLine& Line : Lines)
                {
                    ResolveFlexible(Line, MainSize);
                    PlaceAlongMain(Line, MainSize, Style.JustifyContent, bReverse);
                }

                for (int32 Index = 0; CrossGap > 0.0f && Index < Lines.Num() - 1; ++Index)
                {
                    for (FFlexItem& Item : Lines[Index].Items)
                    {
                        Item.Cross.MarginB += CrossGap;
                        Item.Cross.Edges += CrossGap;
                    }
                }
                const bool bKnownCross = CrossRoom >= 0.0f && bOneLine;
                const auto Stretches = [](const FFlexItem& Item) { return Item.Align == EUIAlign::Stretch && Item.Cross.bAutoSize && !Item.Cross.bAutoMarginA && !Item.Cross.bAutoMarginB; };
                for (FFlexItem& Item : Items)
                {
                    if (bKnownCross && Stretches(Item))
                    {
                        continue;
                    }
                    const float Own = bRow ? Item.Box.Content.y : Item.Box.Content.x;
                    if (Own >= 0.0f)
                    {
                        Item.WantedCross = Own + Item.Cross.Edges;
                    }
                    else if (bRow)
                    {
                        Item.Box.Content.x = Item.InnerMain();
                        FUILayoutOutput Measured;
                        Format(Flex, *Item.Element, &Item.Box, true, true, false, Measured);
                        Item.WantedCross = Measured.Box.Content.y + Item.Cross.Edges;
                    }
                    else
                    {
                        Item.WantedCross = FitWidth(*Item.Element, ForItems) + Item.Cross.Edges;
                    }
                }

                for (FFlexLine& Line : Lines)
                {
                    if (bKnownCross)
                    {
                        Line.Cross = CrossRoom;
                        continue;
                    }
                    for (const FFlexItem& Item : Line.Items)
                    {
                        Line.Cross = Math::Max(Line.Cross, Item.WantedCross);
                    }
                    Line.Cross = bOneLine ? KeepWithin(Line.Cross, LeastCross, MostCross) : Line.Cross;
                }
                const auto AllCross = [&] { return SumOf(Lines, [](const FFlexLine& Line) { return Line.Cross; }); };
                if (CrossRoom >= 0.0f && Style.AlignContent == EUIDistribute::Stretch)
                {
                    int32 Free = int32(CrossRoom - AllCross());
                    for (int32 Index = 0; Free > 0 && Index < Lines.Num(); ++Index)
                    {
                        const int32 Share = Free / (Lines.Num() - Index);
                        Free -= Share;
                        Lines[Index].Cross += float(Share);
                    }
                }
                for (FFlexLine& Line : Lines)
                {
                    for (FFlexItem& Item : Line.Items)
                    {
                        Item.CrossSize = Stretches(Item) ? KeepWithin(Line.Cross - Item.Cross.Edges, Item.Cross.Least, Item.Cross.Most) + Item.Cross.Edges : Item.WantedCross;
                    }
                    PlaceAcross(Line, bWrapReverse);
                }

                const float LinesCross = AllCross();
                const float CrossSize = KeepWithin(CrossRoom >= 0.0f ? CrossRoom : LinesCross, LeastCross, MostCross);
                if (CrossSize - LinesCross > 0.0f)
                {
                    Distribute(Lines, Style.AlignContent, CrossSize - LinesCross);
                }
                float Cursor = 0.0f;
                bool bBaseline = false;
                const FVector2 Corner = Flex.Box.ContentOffset();
                const auto ToVector = [&](float Main, float Cross) { return bRow ? FVector2(Main, Cross) : FVector2(Cross, Main); };
                for (FFlexLine& Line : Lines)
                {
                    Line.At = bWrapReverse ? CrossSize - (Cursor + Line.SpaceA + Line.Cross) : Cursor + Line.SpaceA;
                    Cursor += Line.SpaceA + Line.Cross + Line.SpaceB;
                    for (FFlexItem& Item : Line.Items)
                    {
                        const FVector2 At = ToVector(Item.MainAt, Line.At + Item.CrossAt);
                        Item.Box.Content = ToVector(Item.InnerMain(), Item.InnerCross());
                        FUILayoutOutput Placed;
                        Format(Flex, *Item.Element, &Item.Box, false, true, false, Placed);
                        if (!Flex.bMeasuring)
                        {
                            PlaceOffset(*Item.Element, Corner + At, Flex.Element);
                        }
                        if (!bBaseline && Placed.bLastLine)
                        {
                            bBaseline = true;
                            Out.Baseline = Placed.LastLine + Corner.y + At.y;
                        }
                        Out.Visible = LargerOf(Out.Visible, At + Placed.Overflow);
                        Out.Scrollable = LargerOf(Out.Scrollable, At + Item.Box.BorderSize() + FVector2(Item.Box.Margin[UIRight], Item.Box.Margin[UIBottom]));
                    }
                }
                Out.Size = ToVector(MainSize, CrossSize);
            }

            // Tables

            // A row or a column.
            struct FTrack
            {
                FUIElement* Element = nullptr;
                float       Size = 0.0f;
                // How many shares of the free space it takes, zero for a settled size.
                float       Share = 1.0f;
                float       Least = 0.0f;
                float       Most = kUnlimited;
                float       EdgesA = 0.0f;
                float       EdgesB = 0.0f;
                float       At = 0.0f;
                bool        bSized = false;
            };

            struct FCell
            {
                FUIElement* Element = nullptr;
                FUIBox      Box;
                int32       Row = 0;
                int32       Column = 0;
                int32       LastRow = 0;
                int32       LastColumn = 0;
            };

            struct FGrid
            {
                TVector<FTrack, 8>  Columns;
                TVector<FTrack, 16> Rows;
                TVector<FCell, 32>  Cells;
                // The first row below the cell that reaches into each column.
                TVector<int32, 8>   FreeFrom;
            };

            static void SizeTrack(FTrack& Track, FUIElement& Element, bool bHorizontal, float Base, bool bCell)
            {
                const FFlexSide Side = SideOf(Element.Style.Box, bHorizontal, Base, false);
                const FUILength& Size = bHorizontal ? Element.Style.Box.Width : Element.Style.Box.Height;
                const float Frame = Side.Edges - Side.MarginA - Side.MarginB;
                // A cell is measured with its border, while a row or column adds its edges around the cells.
                const float Added = bCell ? Frame : 0.0f;
                Track.Least = Side.Least > 0.0f ? Side.Least + Added : 0.0f;
                Track.Most = Side.Most < kUnlimited ? Side.Most + Added : kUnlimited;
                Track.EdgesA = bCell ? Side.MarginA : Side.EdgesA;
                Track.EdgesB = bCell ? Side.MarginB : Side.Edges - Side.EdgesA;
                Track.bSized = !Size.IsAuto();
                if (Size.Kind == EUILengthKind::Percent && Size.Value >= 100.0f)
                {
                    Track.Share = Size.Value * 0.01f;
                }
                else if (Track.bSized)
                {
                    const float Given = Element.Style.Box.BoxSizing == EUIBoxSizing::BorderBox ? Math::Max(0.0f, Size.Resolve(Base) - Frame) : Size.Resolve(Base);
                    Track.Share = 0.0f;
                    Track.Size = KeepWithin(Given + Added, Track.Least, Track.Most);
                }
            }

            template<typename TTracks>
            static float PlaceTracks(TTracks& Tracks, float Room, float Gap)
            {
                float Taken = Gap * float(Math::Max(Tracks.Num() - 1, 0)) + SumOf(Tracks, [](const FTrack& Track) { return Track.EdgesA + Track.EdgesB; });
                for (bool bAgain = true; bAgain;)
                {
                    bAgain = false;
                    const float Free = Math::Max(0.0f, Room - Taken - SumOf(Tracks, [](const FTrack& Track) { return Track.Share == 0.0f ? Track.Size : 0.0f; }));
                    const float PerShare = Free / Math::Max(1.0f, SumOf(Tracks, [](const FTrack& Track) { return Track.Share; }));
                    for (FTrack& Track : Tracks)
                    {
                        if (Track.Share > 0.0f)
                        {
                            Track.Size = KeepWithin(Track.Share * PerShare, Track.Least, Track.Most);
                            if (Track.Size != Track.Share * PerShare)
                            {
                                Track.Share = 0.0f;
                                bAgain = true;
                            }
                        }
                    }
                }
                float Cursor = 0.0f;
                for (FTrack& Track : Tracks)
                {
                    Track.At = Cursor + Track.EdgesA;
                    Cursor = Track.At + Track.Size + Track.EdgesB + Gap;
                }
                return Math::Max(Cursor - Gap, 0.0f);
            }

            template<typename TTracks>
            static float SpanOf(const TTracks& Tracks, int32 First, int32 Last) { return Tracks[Last].At + Tracks[Last].Size - Tracks[First].At; }

            void AddRow(FContainer& Table, FGrid& Grid, FUIElement* Row, TSpan<FUIElement* const> Loose, FVector2 Base)
            {
                const int32 RowIndex = Grid.Rows.Num();
                FTrack& Track = Grid.Rows.AddDefaultedGetRef();
                Track.Element = Row;
                Track.Share = 0.0f;
                if (Row)
                {
                    SizeTrack(Track, *Row, false, Base.y, false);
                }
                TVector<FUIElement*, 16> Cells;
                for (FUIElement* Cell = Row ? Row->FirstChild : nullptr; Cell; Cell = Cell->Next)
                {
                    Cells.Add(Cell);
                }
                for (FUIElement* Cell : Loose)
                {
                    Cells.Add(Cell);
                }
                int32 Column = 0;
                for (FUIElement* Cell : Cells)
                {
                    if (Cell->bText || Cell->bInternal || Cell->Style.Box.Display != EUIDisplay::TableCell)
                    {
                        continue;
                    }
                    while (Column < Grid.FreeFrom.Num() && Grid.FreeFrom[Column] > RowIndex)
                    {
                        ++Column;
                    }
                    const int32 Across = Math::Max(1, int32(Cell->NumberAttribute(Names.ColSpan, 1.0f)));
                    const int32 Down = Math::Max(1, int32(Cell->NumberAttribute(Names.RowSpan, 1.0f)));
                    const int32 LastColumn = Column + Across - 1;
                    while (RowIndex == 0 && Grid.Columns.Num() <= LastColumn)
                    {
                        FTrack& Added = Grid.Columns.AddDefaultedGetRef();
                        if (Across == 1)
                        {
                            SizeTrack(Added, *Cell, true, Base.x, true);
                        }
                    }
                    if (LastColumn >= Grid.Columns.Num())
                    {
                        break;
                    }
                    Grid.FreeFrom.SetNum(Math::Max(Grid.FreeFrom.Num(), LastColumn + 1));
                    for (int32 Index = Column; Index <= LastColumn; ++Index)
                    {
                        Grid.FreeFrom[Index] = RowIndex + Down;
                    }
                    Grid.Cells.Add({ Cell, BuildBox(*Cell, Base, EBoxRole::Unaligned), RowIndex, Column, RowIndex + Down - 1, LastColumn });
                    if (Cell->Style.Box.Position == EUIPosition::Relative && !Table.bMeasuring)
                    {
                        Table.Relative.AddUnique(Cell);
                    }
                    Column = LastColumn + 1;
                }
            }

            void GatherGrid(FContainer& Table, FGrid& Grid, FVector2 Base)
            {
                TVector<FUIElement*, 8> Loose;
                const auto FlushLoose = [&]
                {
                    if (!Loose.IsEmpty())
                    {
                        AddRow(Table, Grid, nullptr, Loose, Base);
                        Loose.Reset();
                    }
                };
                const auto AddColumn = [&](FUIElement& Column)
                {
                    for (int32 Left = Math::Max(1, int32(Column.NumberAttribute(Names.Span, 1.0f))); Left > 0; --Left)
                    {
                        FTrack& Track = Grid.Columns.AddDefaultedGetRef();
                        SizeTrack(Track, Column, true, Base.x, false);
                        Track.Element = &Column;
                    }
                };
                for (FUIElement* Child = Table.Element->FirstChild; Child; Child = Child->Next)
                {
                    if (Child->bText || Child->bInternal)
                    {
                        continue;
                    }
                    const EUIDisplay Display = Child->Style.Box.Display;
                    if (Display == EUIDisplay::TableCell)
                    {
                        Loose.Add(Child);
                        continue;
                    }
                    FlushLoose();
                    if (Display == EUIDisplay::TableRow)
                    {
                        AddRow(Table, Grid, Child, {}, Base);
                    }
                    else if (Display == EUIDisplay::TableColumn && Grid.Rows.IsEmpty())
                    {
                        AddColumn(*Child);
                    }
                    else if (Display == EUIDisplay::TableRowGroup || (Display == EUIDisplay::TableColumnGroup && Grid.Rows.IsEmpty()))
                    {
                        for (FUIElement* Inner = Child->FirstChild; Inner; Inner = Inner->Next)
                        {
                            if (!Inner->bText && Inner->Style.Box.Display == EUIDisplay::TableRow && Display == EUIDisplay::TableRowGroup)
                            {
                                AddRow(Table, Grid, Inner, {}, Base);
                            }
                            else if (!Inner->bText && Inner->Style.Box.Display == EUIDisplay::TableColumn && Display == EUIDisplay::TableColumnGroup)
                            {
                                AddColumn(*Inner);
                            }
                        }
                    }
                }
                FlushLoose();
            }

            void FormatTable(FContainer& Parent, FUIElement& Element, const FUIBox* Given, FVector2 Containing, bool bMeasuring, FUIFormattingCache& Cache, FUILayoutOutput& Out)
            {
                FContainer Table;
                Begin(Table, Parent, Element, bMeasuring, false, &Cache);
                Table.bScrolls = false;
                Table.Box = Given ? *Given : BuildBox(Element, Containing, EBoxRole::Block);
                const FVector2 Base(Table.Box.Content.x, Math::Max(0.0f, Table.Box.Content.y));
                FVector2 Least;
                FVector2 Most;
                Limits(Element.Style.Box, Table.Box, Containing, true, Least.x, Most.x);
                Limits(Element.Style.Box, Table.Box, Containing, false, Least.y, Most.y);
                Least.x = Element.Style.Box.Width.IsAuto() ? Least.x : Math::Max(Least.x, Base.x);
                Least.y = Element.Style.Box.Height.IsAuto() ? Least.y : Math::Max(Least.y, Base.y);
                const FVector2 Gap(Element.Style.Box.ColumnGap.Resolve(Base.x), Element.Style.Box.RowGap.Resolve(Base.y));

                FGrid Grid;
                GatherGrid(Table, Grid, Base);
                const auto WithoutFrameY = [](float Height, const FUIBox& Box) { return Math::Max(0.0f, Height - Box.FrameY()); };
                const auto MeasureCell = [&](FCell& Cell)
                {
                    if (Cell.Box.Content.y < 0.0f)
                    {
                        FUILayoutOutput Measured;
                        Format(Table, *Cell.Element, &Cell.Box, true, true, false, Measured);
                        Cell.Box.Content = Measured.Box.Content;
                    }
                };

                FVector2 Size;
                Size.x = KeepWithin(PlaceTracks(Grid.Columns, Base.x, Gap.x), Least.x, Most.x);
                for (FCell& Cell : Grid.Cells)
                {
                    Cell.Box.Content.x = Math::Max(0.0f, SpanOf(Grid.Columns, Cell.Column, Cell.LastColumn) - Cell.Box.FrameX());
                }
                TVector<bool, 32> StretchedCells;
                for (FCell& Cell : Grid.Cells)
                {
                    const EUIVerticalAlign Align = Cell.Element->Style.Box.VerticalAlign;
                    StretchedCells.Add(Cell.Box.Content.y < 0.0f && Align != EUIVerticalAlign::Middle && Align != EUIVerticalAlign::Bottom);
                }
                for (int32 Row = 0; Row < Grid.Rows.Num(); ++Row)
                {
                    FTrack& Track = Grid.Rows[Row];
                    if (Track.bSized)
                    {
                        continue;
                    }
                    Track.Share = 0.0f;
                    for (FCell& Cell : Grid.Cells)
                    {
                        if (Cell.LastRow != Row)
                        {
                            continue;
                        }
                        MeasureCell(Cell);
                        float Above = Gap.y * float(Cell.LastRow - Cell.Row);
                        for (int32 Index = Cell.Row; Index < Row; ++Index)
                        {
                            Above += Grid.Rows[Index].Size + Grid.Rows[Index].EdgesA + Grid.Rows[Index].EdgesB;
                        }
                        Track.Size = Math::Max(Track.Size, Cell.Box.BorderSize().y - Above);
                    }
                    Track.Size = KeepWithin(Track.Size, Track.Least, Track.Most);
                }
                Size.y = KeepWithin(Math::Max(PlaceTracks(Grid.Rows, Base.y, Gap.y), Base.y), Least.y, Most.y);

                const FVector2 Corner = Table.Box.ContentOffset();
                FVector2 Visible(0.0f, 0.0f);
                float Baseline = 0.0f;
                bool bBaseline = false;
                for (int32 Index = 0; Index < Grid.Cells.Num(); ++Index)
                {
                    FCell& Cell = Grid.Cells[Index];
                    if (Cell.LastRow >= Grid.Rows.Num())
                    {
                        continue;
                    }
                    const float Height = SpanOf(Grid.Rows, Cell.Row, Cell.LastRow);
                    MeasureCell(Cell);
                    if (StretchedCells[Index])
                    {
                        Cell.Box.Content.y = WithoutFrameY(Height, Cell.Box);
                    }
                    if (const float Extra = Height - Cell.Box.BorderSize().y; Extra > 0.0f)
                    {
                        const EUIVerticalAlign Align = Cell.Element->Style.Box.VerticalAlign;
                        const float Top = Align == EUIVerticalAlign::Bottom ? Extra : Align == EUIVerticalAlign::Middle ? 0.5f * Extra : 0.0f;
                        Cell.Box.Padding[UITop] += Top;
                        Cell.Box.Padding[UIBottom] += Extra - Top;
                    }
                    FUILayoutOutput Placed;
                    Format(Table, *Cell.Element, &Cell.Box, false, true, false, Placed);
                    const FVector2 At(Grid.Columns[Cell.Column].At, Grid.Rows[Cell.Row].At);
                    if (!bMeasuring)
                    {
                        PlaceOffset(*Cell.Element, Corner + At, &Element);
                    }
                    if (!bBaseline && Placed.bLastLine)
                    {
                        bBaseline = true;
                        Baseline = Placed.LastLine + Corner.y + At.y;
                    }
                    Visible = LargerOf(Visible, At + Placed.Overflow);
                }
                if (!bMeasuring)
                {
                    for (const FTrack& Row : Grid.Rows)
                    {
                        PlaceTrack(Row, Element, Base, Corner, Size.x, true);
                    }
                    for (const FTrack& Column : Grid.Columns)
                    {
                        PlaceTrack(Column, Element, Base, Corner, Size.y, false);
                    }
                }

                if (Size != Table.Box.Content)
                {
                    Table.Box.Content = Size;
                    BlockWidth(Element, Table.Box, Least.x, Most.x, Containing, true);
                    BlockHeight(Element.Style.Box, Table.Box, Least.y, Most.y, Containing.y);
                }
                SubmitBox(Table, Visible, FVector2(0.0f, 0.0f), Table.Box, -1.0f, Out.Overflow);
                ClosePositioned(Table);
                Out.Box = Table.Box;
                Out.FitSize = Table.Box.Content;
                Out.Baseline = Table.Box.BorderSize().y + Table.Box.Margin[UIBottom] - Baseline;
                if (!bMeasuring)
                {
                    Element.Baseline = Out.Baseline;
                }
            }

            void PlaceTrack(const FTrack& Track, FUIElement& Table, FVector2 Base, FVector2 Corner, float Across, bool bRow)
            {
                if (!Track.Element)
                {
                    return;
                }
                FUIBox Box = BuildBox(*Track.Element, Base, EBoxRole::Inline);
                const float Before = bRow ? Box.Border[UITop] + Box.Padding[UITop] : Box.Border[UILeft] + Box.Padding[UILeft];
                Box.Content = bRow ? FVector2(Across - Box.FrameX() - Box.MarginX(), Track.Size) : FVector2(Track.Size, Across - Box.FrameY() - Box.MarginY());
                PlaceBox(*Track.Element, Box);
                Track.Element->ScrollableSize = Box.PaddingSize();
                PlaceOffset(*Track.Element, Corner + (bRow ? FVector2(Box.Margin[UILeft], Track.At - Before) : FVector2(Track.At - Before, Box.Margin[UITop])), &Table);
            }

            FUIContext&          Context;
            const FUINames&      Names;
            FUILineBreaker::FLine Scratch;
            TVector<FUIElement*> Scrolled;
        };
    }

    void UILayout::Run(FUIDocument& Document)
    {
        FUIElement& Root = *Document.Root;
        if (Root.bLayoutDirty)
        {
            FFormatter Formatter(Document.Context);
            FContainer Window;
            Window.Box.Content = Document.Context.Size;
            FUILayoutOutput Out;
            Formatter.Format(Window, Root, nullptr, false, true, false, Out);
            Formatter.FinishScrolling();
        }
        const FUIBoxStyle& Style = Root.Style.Box;
        const FVector2 Size = Document.Context.Size;
        const FVector2 Outer = Root.Box.MarginSize();
        FVector2 At(0.0f, 0.0f);
        At.x = !Style.Inset[UILeft].IsAuto() ? Style.Inset[UILeft].Resolve(Size.x) : !Style.Inset[UIRight].IsAuto() ? Size.x - Outer.x - Style.Inset[UIRight].Resolve(Size.x) : 0.0f;
        At.y = !Style.Inset[UITop].IsAuto() ? Style.Inset[UITop].Resolve(Size.y) : !Style.Inset[UIBottom].IsAuto() ? Size.y - Outer.y - Style.Inset[UIBottom].Resolve(Size.y) : 0.0f;
        FFormatter::PlaceOffset(Root, At + FVector2(Root.Box.Margin[UILeft], Root.Box.Margin[UITop]), nullptr);
    }

    FUIBox UILayout::MakeBox(FUIElement& Element, FVector2 Containing)
    {
        return FFormatter(Element.Context).BuildBox(Element, Containing, EBoxRole::Block);
    }

    void UILayout::Format(FUIElement& Element, FVector2 Containing, const FUIBox* Box)
    {
        FFormatter Formatter(Element.Context);
        FContainer Surrounding;
        Surrounding.Box.Content = Containing;
        FUILayoutOutput Out;
        Formatter.Format(Surrounding, Element, Box, false, true, false, Out);
        Formatter.FinishScrolling();
    }

    void UILayout::SetBox(FUIElement& Element, const FUIBox& Box)
    {
        if (!(Element.Box == Box) || !Element.ExtraBoxes.IsEmpty())
        {
            Element.Box = Box;
            Element.ExtraBoxes.Reset();
            Element.DirtyPaint();
            Element.Document->bOffsetsDirty = true;
        }
        Element.ScrollableSize = Box.PaddingSize();
    }

    void UILayout::SetOffset(FUIElement& Element, FVector2 Offset, FUIElement* OffsetParent)
    {
        FFormatter::PlaceOffset(Element, Offset, OffsetParent);
    }
}
