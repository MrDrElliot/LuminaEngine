#include "RuntimePCH.h"
#include "RectPacker.h"
#include "Containers/Algorithm.h"
#include "Core/Templates/NumericLimits.h"

namespace Lumina::RectPacker
{
    namespace
    {
        struct FSkylineNode
        {
            uint32 X;
            uint32 Y;
            uint32 Width;
        };

        class FSkyline
        {
        public:
            FSkyline(uint32 InWidth, uint32 InHeight)
                : Width(InWidth), Height(InHeight)
            {
                Nodes.Add(FSkylineNode{ 0, 0, Width });
            }

            bool Insert(uint32 RectWidth, uint32 RectHeight, FUIntVector2& OutPosition)
            {
                uint32 BestTop   = TNumericLimits<uint32>::Max();
                uint32 BestWidth = TNumericLimits<uint32>::Max();
                int32  BestNode  = -1;
                uint32 BestY     = 0;

                for (int32 i = 0; i < (int32)Nodes.Num(); ++i)
                {
                    uint32 Y = 0;
                    if (!Fits(i, RectWidth, RectHeight, Y))
                    {
                        continue;
                    }

                    // Lowest top edge first keeps the skyline flat, and the narrower ledge wastes less on ties.
                    const uint32 Top = Y + RectHeight;
                    if (Top < BestTop || (Top == BestTop && Nodes[i].Width < BestWidth))
                    {
                        BestTop   = Top;
                        BestWidth = Nodes[i].Width;
                        BestNode  = i;
                        BestY     = Y;
                    }
                }

                if (BestNode < 0)
                {
                    return false;
                }

                OutPosition = FUIntVector2(Nodes[BestNode].X, BestY);
                Raise(BestNode, RectWidth, BestY + RectHeight);
                return true;
            }

        private:
            bool Fits(int32 NodeIndex, uint32 RectWidth, uint32 RectHeight, uint32& OutY) const
            {
                const uint32 X = Nodes[NodeIndex].X;
                if (X + RectWidth > Width)
                {
                    return false;
                }

                uint32 Remaining = RectWidth;
                uint32 Y = 0;
                for (int32 i = NodeIndex; Remaining > 0; ++i)
                {
                    Y = Math::Max(Y, Nodes[i].Y);
                    if (Y + RectHeight > Height)
                    {
                        return false;
                    }
                    Remaining -= Math::Min(Remaining, Nodes[i].Width);
                }

                OutY = Y;
                return true;
            }

            void Raise(int32 NodeIndex, uint32 RectWidth, uint32 NewY)
            {
                const uint32 X = Nodes[NodeIndex].X;
                Nodes.Insert(FSkylineNode{ X, NewY, RectWidth }, NodeIndex);

                // Trim the ledges the new one now covers.
                const uint32 Right = X + RectWidth;
                int32 i = NodeIndex + 1;
                while (i < (int32)Nodes.Num() && Nodes[i].X < Right)
                {
                    const uint32 NodeRight = Nodes[i].X + Nodes[i].Width;
                    if (NodeRight <= Right)
                    {
                        Nodes.RemoveAt(i);
                        continue;
                    }
                    Nodes[i].Width = NodeRight - Right;
                    Nodes[i].X     = Right;
                    break;
                }

                for (int32 j = 0; j + 1 < (int32)Nodes.Num();)
                {
                    if (Nodes[j].Y == Nodes[j + 1].Y)
                    {
                        Nodes[j].Width += Nodes[j + 1].Width;
                        Nodes.RemoveAt(j + 1);
                    }
                    else
                    {
                        ++j;
                    }
                }
            }

            uint32 Width;
            uint32 Height;
            TVector<FSkylineNode> Nodes;
        };

        uint32 RoundSide(uint64 Side, const FPackSettings& Settings)
        {
            const uint64 Aligned = Math::AlignUp(Math::Max<uint64>(Side, 1), Math::Max(Settings.Alignment, 1u));
            return (uint32)(Settings.bPowerOfTwo ? (uint64)Math::NextPowerOfTwo((int)Aligned) : Aligned);
        }

        bool TryPack(TSpan<const FUIntVector2> Slots, TSpan<const int32> Order, FUIntVector2 SheetSize, uint32 Padding, TVector<FUIntVector2>& OutPositions)
        {
            FSkyline Skyline(SheetSize.x, SheetSize.y);
            for (const int32 Index : Order)
            {
                FUIntVector2 Corner;
                if (!Skyline.Insert(Slots[Index].x, Slots[Index].y, Corner))
                {
                    return false;
                }
                OutPositions[Index] = Corner + FUIntVector2(Padding);
            }
            return true;
        }
    }

    TOptional<FPackResult> Pack(TSpan<const FUIntVector2> Sizes, const FPackSettings& Settings)
    {
        FPackResult Result;
        if (Sizes.IsEmpty())
        {
            return Result;
        }

        const uint32 Alignment = Math::Max(Settings.Alignment, 1u);
        TVector<FUIntVector2> Slots;
        Slots.Reserve(Sizes.Num());
        uint64 TotalArea = 0;
        uint32 Widest  = 0;
        uint32 Tallest = 0;
        for (const FUIntVector2& Size : Sizes)
        {
            const FUIntVector2 Slot(
                (uint32)Math::AlignUp(Size.x + Settings.Padding * 2, Alignment),
                (uint32)Math::AlignUp(Size.y + Settings.Padding * 2, Alignment));
            if (Size.x == 0 || Size.y == 0 || Slot.x > Settings.MaxSize || Slot.y > Settings.MaxSize)
            {
                return NullOpt;
            }
            Slots.Add(Slot);
            TotalArea += (uint64)Slot.x * Slot.y;
            Widest  = Math::Max(Widest, Slot.x);
            Tallest = Math::Max(Tallest, Slot.y);
        }

        // Tallest first, so each row's ledge is set by its largest member and the short ones fill in behind it.
        TVector<int32> Order;
        Order.Reserve(Slots.Num());
        for (int32 i = 0; i < (int32)Slots.Num(); ++i)
        {
            Order.Add(i);
        }
        Algo::Sort(Order, [&Slots](int32 A, int32 B)
        {
            if (Slots[A].y != Slots[B].y)
            {
                return Slots[A].y > Slots[B].y;
            }
            return Slots[A].x > Slots[B].x;
        });

        const uint32 MinSide = RoundSide((uint64)Math::Sqrt((double)TotalArea), Settings);
        FUIntVector2 Sheet(Math::Max(MinSide, RoundSide(Widest, Settings)), Math::Max(MinSide, RoundSide(Tallest, Settings)));
        Result.Positions.SetNum(Slots.Num());

        while (Sheet.x <= Settings.MaxSize && Sheet.y <= Settings.MaxSize)
        {
            if ((uint64)Sheet.x * Sheet.y >= TotalArea && TryPack(Slots, Order, Sheet, Settings.Padding, Result.Positions))
            {
                // The sheet that fit can still have empty rows or columns past the last slot.
                FUIntVector2 Used(0u);
                for (int32 i = 0; i < (int32)Slots.Num(); ++i)
                {
                    const FUIntVector2 SlotMax = Result.Positions[i] - FUIntVector2(Settings.Padding) + Slots[i];
                    Used = FUIntVector2(Math::Max(Used.x, SlotMax.x), Math::Max(Used.y, SlotMax.y));
                }
                Result.Size = FUIntVector2(Math::Min(Sheet.x, RoundSide(Used.x, Settings)), Math::Min(Sheet.y, RoundSide(Used.y, Settings)));
                return Result;
            }

            // Growing the shorter side keeps the sheet near square, which mips and compression both prefer.
            uint32& Grow = (Sheet.y < Sheet.x) ? Sheet.y : Sheet.x;
            const uint32 Step = Settings.bPowerOfTwo ? Grow : Math::Max(Alignment, Grow / 8u);
            Grow = RoundSide((uint64)Grow + Step, Settings);
        }

        return NullOpt;
    }
}
