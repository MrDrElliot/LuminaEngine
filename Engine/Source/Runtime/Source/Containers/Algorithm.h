#pragma once

#include <concepts>
#include <iterator>
#include <new>
#include <type_traits>
#include <utility>

#include "ContainerAllocator.h"
#include "ContainerTraits.h"
#include "Memory/Swap.h"
#include "Memory/Construct.h"
#include "Invoke.h"
#include "Lumina.h"

namespace Lumina::Algo
{
    struct FLess
    {
        template <typename TLeft, typename TRight>
        requires requires(const TLeft& Left, const TRight& Right) { { Left < Right } -> std::convertible_to<bool>; }
        NODISCARD constexpr static bool operator()(const TLeft& Left, const TRight& Right)
        {
            return Left < Right;
        }
    };

    // Projection that leaves the element alone, so a call with no projection costs nothing.
    struct FIdentity
    {
        template <typename T>
        NODISCARD constexpr static T&& operator()(T&& Value)
        {
            return static_cast<T&&>(Value);
        }
    };
    
    // Free begin and end so a C array of static table entries is a range like any container.
    template <typename TRange>
    requires requires(TRange& Range) { std::begin(Range); }
    NODISCARD constexpr decltype(auto) Begin(TRange&& Range)
    {
        return std::begin(Range);
    }

    template <typename TRange>
    requires requires(TRange& Range) { std::end(Range); }
    NODISCARD constexpr decltype(auto) End(TRange&& Range)
    {
        return std::end(Range);
    }
    
    template<typename TRange, int64 Size>
    NODISCARD constexpr decltype(auto) Begin(TRange (&Array)[Size])
    {
        return Array;
    }
    
    template<typename TRange, int64 Size>
    NODISCARD constexpr decltype(auto) End(TRange (&Array)[Size])
    {
        return Array + Size;
    }

    namespace Private
    {
        // Excludes iterators, which is what keeps two-argument calls off the iterator-pair overloads.
        template <typename T>
        concept Range = requires(T& Container)
        {
            std::begin(Container);
            std::end(Container);
        };

        // Routes through Invoke so &FThing::Field and &FThing::Method work wherever a callable does.
        template <typename TProj, typename TElem>
        requires std::invocable<TProj&, TElem>
        NODISCARD constexpr decltype(auto) Project(TProj& Proj, TElem&& Elem)
        {
            return Containers::Invoke(Proj, static_cast<TElem&&>(Elem));
        }

        // Wraps a projection into the unary predicate the iterator overloads already take.
        template <typename TProj, typename T>
        NODISCARD constexpr auto EqualsBy(TProj& Proj, const T& Value)
        {
            return [&Proj, &Value](auto&& Elem) -> bool { return Project(Proj, Elem) == Value; };
        }

        // Wraps a caller's predicate so a member pointer is accepted in its place.
        template <typename TPred>
        NODISCARD constexpr auto AsPredicate(TPred& Pred)
        {
            return [&Pred](auto&& Elem) -> bool { return static_cast<bool>(Project(Pred, Elem)); };
        }

        template <typename TRange>
        using TIterOf = decltype(std::begin(std::declval<TRange&>()));

        template <typename TPred, typename TIt>
        concept UnaryPredicate = std::predicate<TPred&, std::iter_reference_t<TIt>>;

        template <typename TPred, typename TIt>
        concept BinaryPredicate = std::predicate<TPred&, std::iter_reference_t<TIt>, std::iter_reference_t<TIt>>;

        template <typename TIt, typename T>
        concept ComparableTo = requires(std::iter_reference_t<TIt> Element, const T& Value) { { Element == Value } -> std::convertible_to<bool>; };

        template <typename TProj, typename TIt, typename T>
        concept ProjectsComparableTo = std::invocable<TProj&, std::iter_reference_t<TIt>>
            && requires(TProj& Proj, std::iter_reference_t<TIt> Element, const T& Value) { { Containers::Invoke(Proj, Element) == Value } -> std::convertible_to<bool>; };

        template <typename TProj, typename TIt, typename T>
        concept FoldsInto = std::invocable<TProj&, std::iter_reference_t<TIt>>
            && requires(TProj& Proj, std::iter_reference_t<TIt> Element, T Accumulator) { Accumulator = std::move(Accumulator) + Containers::Invoke(Proj, Element); };

        template <typename TIt>
        using TValue = typename std::iterator_traits<TIt>::value_type;

        template <typename TIt>
        using TDiff = typename std::iterator_traits<TIt>::difference_type;

        // Elements that are trivially relocatable but not trivially copyable relocate their bytes, rather than move three times.
        template <typename TIt>
        inline constexpr bool bRelocateInPlace = std::contiguous_iterator<TIt>
            && TIsTriviallyRelocatable_V<TValue<TIt>> && !std::is_trivially_copyable_v<TValue<TIt>>;

        template <std::forward_iterator TIt>
        FORCEINLINE constexpr void IterSwap(TIt Left, TIt Right)
        {
            if constexpr (bRelocateInPlace<TIt>)
            {
                if !consteval
                {
                    Memory::Swap(*Left, *Right);
                    return;
                }
            }
            TValue<TIt> Temp = std::move(*Left);
            *Left = std::move(*Right);
            *Right = std::move(Temp);
        }

        template <bool bConstruct, std::input_or_output_iterator TDest, typename TSource>
        FORCEINLINE void PlaceMove(TDest Dest, TSource&& Source)
        {
            if constexpr (bConstruct)
            {
                Memory::ConstructAt(&*Dest, std::move(Source));
            }
            else
            {
                *Dest = std::move(Source);
            }
        }
    }

    template <std::input_iterator TIt, typename T>
    requires Private::ComparableTo<TIt, T>
    NODISCARD constexpr TIt Find(TIt First, TIt Last, const T& Value)
    {
        for (; First != Last; ++First)
        {
            if (*First == Value)
            {
                break;
            }
        }

        return First;
    }

    template <std::input_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    NODISCARD constexpr TIt FindIf(TIt First, TIt Last, TPred Pred)
    {
        for (; First != Last; ++First)
        {
            if (Pred(*First))
            {
                break;
            }
        }

        return First;
    }

    template <std::input_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    NODISCARD constexpr TIt FindIfNot(TIt First, TIt Last, TPred Pred)
    {
        for (; First != Last; ++First)
        {
            if (!Pred(*First))
            {
                break;
            }
        }

        return First;
    }

    template <std::input_iterator TIt, typename T>
    requires Private::ComparableTo<TIt, T>
    NODISCARD constexpr bool Contains(TIt First, TIt Last, const T& Value)
    {
        return Find(First, Last, Value) != Last;
    }

    template <std::input_iterator TIt, typename T>
    requires Private::ComparableTo<TIt, T>
    NODISCARD constexpr Private::TDiff<TIt> Count(TIt First, TIt Last, const T& Value)
    {
        Private::TDiff<TIt> Total = 0;
        for (; First != Last; ++First)
        {
            Total += (*First == Value) ? 1 : 0;
        }

        return Total;
    }

    template <std::input_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    NODISCARD constexpr Private::TDiff<TIt> CountIf(TIt First, TIt Last, TPred Pred)
    {
        Private::TDiff<TIt> Total = 0;
        for (; First != Last; ++First)
        {
            Total += Pred(*First) ? 1 : 0;
        }

        return Total;
    }

    template <std::input_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    NODISCARD constexpr bool AllOf(TIt First, TIt Last, TPred Pred)
    {
        return FindIfNot(First, Last, Pred) == Last;
    }

    template <std::input_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    NODISCARD constexpr bool AnyOf(TIt First, TIt Last, TPred Pred)
    {
        return FindIf(First, Last, Pred) != Last;
    }

    template <std::input_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    NODISCARD constexpr bool NoneOf(TIt First, TIt Last, TPred Pred)
    {
        return FindIf(First, Last, Pred) == Last;
    }

    template <std::input_iterator TIt, std::invocable<std::iter_reference_t<TIt>> TFunc>
    constexpr TFunc ForEach(TIt First, TIt Last, TFunc Func)
    {
        for (; First != Last; ++First)
        {
            Func(*First);
        }

        return Func;
    }

    template <std::input_iterator TIt1, std::input_iterator TIt2>
    requires Private::ComparableTo<TIt1, std::iter_value_t<TIt2>>
    NODISCARD constexpr bool Equal(TIt1 First1, TIt1 Last1, TIt2 First2)
    {
        for (; First1 != Last1; ++First1, ++First2)
        {
            if (!(*First1 == *First2))
            {
                return false;
            }
        }

        return true;
    }

    template <std::forward_iterator TIt, typename T>
    requires std::indirectly_writable<TIt, const T&>
    constexpr void Fill(TIt First, TIt Last, const T& Value)
    {
        for (; First != Last; ++First)
        {
            *First = Value;
        }
    }

    template <std::forward_iterator TIt, std::weakly_incrementable T>
    requires std::indirectly_writable<TIt, const T&>
    constexpr void Iota(TIt First, TIt Last, T Value)
    {
        for (; First != Last; ++First, ++Value)
        {
            *First = Value;
        }
    }

    template <std::input_iterator TIt, std::weakly_incrementable TOut>
    requires std::indirectly_copyable<TIt, TOut>
    constexpr TOut Copy(TIt First, TIt Last, TOut Out)
    {
        for (; First != Last; ++First, ++Out)
        {
            *Out = *First;
        }

        return Out;
    }

    template <std::input_iterator TIt, std::weakly_incrementable TOut, Private::UnaryPredicate<TIt> TPred>
    requires std::indirectly_copyable<TIt, TOut>
    constexpr TOut CopyIf(TIt First, TIt Last, TOut Out, TPred Pred)
    {
        for (; First != Last; ++First)
        {
            if (Pred(*First))
            {
                *Out = *First;
                ++Out;
            }
        }

        return Out;
    }

    template <std::input_iterator TIt, std::weakly_incrementable TOut, std::invocable<std::iter_reference_t<TIt>> TFunc>
    requires std::indirectly_writable<TOut, std::invoke_result_t<TFunc&, std::iter_reference_t<TIt>>>
    constexpr TOut Transform(TIt First, TIt Last, TOut Out, TFunc Func)
    {
        for (; First != Last; ++First, ++Out)
        {
            *Out = Func(*First);
        }

        return Out;
    }

    template <std::forward_iterator TIt, typename T>
    requires Private::ComparableTo<TIt, T> && std::indirectly_writable<TIt, const T&>
    constexpr void Replace(TIt First, TIt Last, const T& Old, const T& New)
    {
        for (; First != Last; ++First)
        {
            if (*First == Old)
            {
                *First = New;
            }
        }
    }

    template <std::forward_iterator TIt, Private::UnaryPredicate<TIt> TPred, typename T>
    requires std::indirectly_writable<TIt, const T&>
    constexpr void ReplaceIf(TIt First, TIt Last, TPred Pred, const T& New)
    {
        for (; First != Last; ++First)
        {
            if (Pred(*First))
            {
                *First = New;
            }
        }
    }

    template <std::bidirectional_iterator TIt>
    requires std::permutable<TIt>
    constexpr void Reverse(TIt First, TIt Last)
    {
        while (First != Last && First != --Last)
        {
            Private::IterSwap(First, Last);
            ++First;
        }
    }

    // Rotates so Middle becomes the first element; returns where the old first element ended up.
    template <std::random_access_iterator TIt>
    requires std::permutable<TIt>
    constexpr TIt Rotate(TIt First, TIt Middle, TIt Last)
    {
        if (First == Middle)
        {
            return Last;
        }

        if (Middle == Last)
        {
            return First;
        }

        Reverse(First, Middle);
        Reverse(Middle, Last);
        Reverse(First, Last);
        return First + (Last - Middle);
    }

    // Shifts every element that is not Value forward; returns the new logical end.
    template <std::permutable TIt, typename T>
    requires Private::ComparableTo<TIt, T>
    constexpr TIt Remove(TIt First, TIt Last, const T& Value)
    {
        TIt Out = Find(First, Last, Value);
        if (Out == Last)
        {
            return Last;
        }

        for (TIt It = Out; ++It != Last; )
        {
            if (!(*It == Value))
            {
                *Out = std::move(*It);
                ++Out;
            }
        }

        return Out;
    }

    template <std::permutable TIt, Private::UnaryPredicate<TIt> TPred>
    constexpr TIt RemoveIf(TIt First, TIt Last, TPred Pred)
    {
        TIt Out = FindIf(First, Last, Pred);
        if (Out == Last)
        {
            return Last;
        }

        for (TIt It = Out; ++It != Last; )
        {
            if (!Pred(*It))
            {
                *Out = std::move(*It);
                ++Out;
            }
        }

        return Out;
    }

    // Collapses runs of adjacent equal elements; returns the new logical end.
    template <std::permutable TIt, Private::BinaryPredicate<TIt> TEqual>
    constexpr TIt Unique(TIt First, TIt Last, TEqual AreEqual)
    {
        if (First == Last)
        {
            return Last;
        }

        TIt Out = First;
        while (++First != Last)
        {
            if (!AreEqual(*Out, *First) && ++Out != First)
            {
                *Out = std::move(*First);
            }
        }

        return ++Out;
    }

    template <std::permutable TIt>
    requires Private::ComparableTo<TIt, std::iter_value_t<TIt>>
    constexpr TIt Unique(TIt First, TIt Last)
    {
        return Unique(First, Last, [](const auto& Left, const auto& Right) { return Left == Right; });
    }

    template <std::forward_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    NODISCARD constexpr TIt MinElement(TIt First, TIt Last, TPred Pred = {})
    {
        if (First == Last)
        {
            return Last;
        }

        TIt Best = First;
        while (++First != Last)
        {
            if (Pred(*First, *Best))
            {
                Best = First;
            }
        }

        return Best;
    }

    template <std::forward_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    NODISCARD constexpr TIt MaxElement(TIt First, TIt Last, TPred Pred = {})
    {
        if (First == Last)
        {
            return Last;
        }

        TIt Best = First;
        while (++First != Last)
        {
            if (Pred(*Best, *First))
            {
                Best = First;
            }
        }

        return Best;
    }

    // On a random-access range the step is a select rather than a branch, so a lookup never mispredicts.
    template <std::random_access_iterator TIt, typename T, typename TPred = FLess>
    requires std::predicate<TPred&, std::iter_reference_t<TIt>, const T&>
    NODISCARD constexpr TIt LowerBound(TIt First, TIt Last, const T& Value, TPred Pred = {})
    {
        if constexpr (std::random_access_iterator<TIt>)
        {
            for (Private::TDiff<TIt> Length = Last - First; Length > 0;)
            {
                const Private::TDiff<TIt> Half = Length / 2;
                First += Pred(First[Half], Value) ? Length - Half : 0;
                Length = Half;
            }
            return First;
        }

        Private::TDiff<TIt> Remaining = Last - First;
        while (Remaining > 0)
        {
            const Private::TDiff<TIt> Half = Remaining / 2;
            TIt Middle = First + Half;
            if (Pred(*Middle, Value))
            {
                First = ++Middle;
                Remaining -= Half + 1;
            }
            else
            {
                Remaining = Half;
            }
        }

        return First;
    }

    template <std::random_access_iterator TIt, typename T, typename TPred = FLess>
    requires std::predicate<TPred&, const T&, std::iter_reference_t<TIt>>
    NODISCARD constexpr TIt UpperBound(TIt First, TIt Last, const T& Value, TPred Pred = {})
    {
        if constexpr (std::random_access_iterator<TIt>)
        {
            for (Private::TDiff<TIt> Length = Last - First; Length > 0;)
            {
                const Private::TDiff<TIt> Half = Length / 2;
                First += Pred(Value, First[Half]) ? 0 : Length - Half;
                Length = Half;
            }
            return First;
        }

        Private::TDiff<TIt> Remaining = Last - First;
        while (Remaining > 0)
        {
            const Private::TDiff<TIt> Half = Remaining / 2;
            TIt Middle = First + Half;
            if (Pred(Value, *Middle))
            {
                Remaining = Half;
            }
            else
            {
                First = ++Middle;
                Remaining -= Half + 1;
            }
        }

        return First;
    }

    template <std::random_access_iterator TIt, typename T, typename TPred = FLess>
    requires std::predicate<TPred&, std::iter_reference_t<TIt>, const T&> && std::predicate<TPred&, const T&, std::iter_reference_t<TIt>>
    NODISCARD constexpr bool BinarySearch(TIt First, TIt Last, const T& Value, TPred Pred = {})
    {
        TIt Found = LowerBound(First, Last, Value, Pred);
        return Found != Last && !Pred(Value, *Found);
    }

    template <std::forward_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    NODISCARD constexpr bool IsSorted(TIt First, TIt Last, TPred Pred = {})
    {
        if (First == Last)
        {
            return true;
        }

        for (TIt Next = First; ++Next != Last; First = Next)
        {
            if (Pred(*Next, *First))
            {
                return false;
            }
        }

        return true;
    }

    namespace Private
    {
        inline constexpr int64 kInsertionSortThreshold = 24;

        // Moves *It back before It - 1; guarded, so a comparator that is no strict weak order, such as NaN keys, stays in bounds.
        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        FORCEINLINE constexpr void InsertBackward(TIt First, TIt It, TPred& Pred)
        {
            using FValue = TValue<TIt>;
            if constexpr (bRelocateInPlace<TIt>)
            {
                if !consteval
                {
                    alignas(FValue) unsigned char Staged[sizeof(FValue)];
                    FValue* Element = std::to_address(It);
                    std::memcpy(Staged, static_cast<void*>(Element), sizeof(FValue));
                    const FValue& Key = *std::launder(reinterpret_cast<const FValue*>(Staged));

                    TIt Hole = It - 1;
                    while (Hole != First && Pred(Key, *(Hole - 1)))
                    {
                        --Hole;
                    }

                    FValue* Target = std::to_address(Hole);
                    std::memmove(static_cast<void*>(Target + 1), static_cast<const void*>(Target), static_cast<size_t>(Element - Target) * sizeof(FValue));
                    std::memcpy(static_cast<void*>(Target), Staged, sizeof(FValue));
                    return;
                }
            }

            FValue Key = std::move(*It);
            TIt Hole = It;
            do
            {
                *Hole = std::move(*(Hole - 1));
                --Hole;
            }
            while (Hole != First && Pred(Key, *(Hole - 1)));
            *Hole = std::move(Key);
        }

        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr void InsertionSort(TIt First, TIt Last, TPred& Pred)
        {
            if (First == Last)
            {
                return;
            }

            for (TIt It = First + 1; It != Last; ++It)
            {
                if (Pred(*It, *(It - 1)))
                {
                    InsertBackward(First, It, Pred);
                }
            }
        }


        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr void SiftDown(TIt First, TDiff<TIt> Root, TDiff<TIt> Count, TPred& Pred)
        {
            TValue<TIt> Value = std::move(First[Root]);
            for (TDiff<TIt> Child = 2 * Root + 1; Child < Count; Child = 2 * Root + 1)
            {
                if (Child + 1 < Count && Pred(First[Child], First[Child + 1]))
                {
                    ++Child;
                }

                if (!Pred(Value, First[Child]))
                {
                    break;
                }

                First[Root] = std::move(First[Child]);
                Root = Child;
            }

            First[Root] = std::move(Value);
        }

        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr void HeapSort(TIt First, TIt Last, TPred& Pred)
        {
            const TDiff<TIt> Count = Last - First;
            if (Count < 2)
            {
                return;
            }

            for (TDiff<TIt> Root = Count / 2 - 1; Root >= 0; --Root)
            {
                SiftDown(First, Root, Count, Pred);
            }

            for (TDiff<TIt> End = Count - 1; End > 0; --End)
            {
                IterSwap(First, First + End);
                SiftDown(First, 0, End, Pred);
            }
        }

        // Puts the median of the three candidates in Result, which gives the partition its sentinels.
        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr void MoveMedianToFirst(TIt Result, TIt A, TIt B, TIt C, TPred& Pred)
        {
            if (Pred(*A, *B))
            {
                if (Pred(*B, *C))      { IterSwap(Result, B); }
                else if (Pred(*A, *C)) { IterSwap(Result, C); }
                else                   { IterSwap(Result, A); }
            }
            else if (Pred(*A, *C))     { IterSwap(Result, A); }
            else if (Pred(*B, *C))     { IterSwap(Result, C); }
            else                       { IterSwap(Result, B); }
        }

        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr TIt UnguardedPartition(TIt First, TIt Last, TIt Pivot, TPred& Pred)
        {
            while (true)
            {
                while (Pred(*First, *Pivot))
                {
                    ++First;
                }

                --Last;
                while (Pred(*Pivot, *Last))
                {
                    --Last;
                }

                if (!(First < Last))
                {
                    return First;
                }

                IterSwap(First, Last);
                ++First;
            }
        }

        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr TIt PartitionAroundMedian(TIt First, TIt Last, TPred& Pred)
        {
            MoveMedianToFirst(First, First + 1, First + (Last - First) / 2, Last - 1, Pred);
            return UnguardedPartition(First + 1, Last, First, Pred);
        }

        template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred>
        constexpr void IntroSortLoop(TIt First, TIt Last, int32 DepthLimit, TPred& Pred)
        {
            while (Last - First > kInsertionSortThreshold)
            {
                if (DepthLimit == 0)
                {
                    HeapSort(First, Last, Pred);
                    return;
                }

                --DepthLimit;
                TIt Cut = PartitionAroundMedian(First, Last, Pred);
                IntroSortLoop(Cut, Last, DepthLimit, Pred);
                Last = Cut;
            }
        }

        template <std::random_access_iterator TIt>
        NODISCARD constexpr int32 DepthLimitFor(TDiff<TIt> Count)
        {
            int32 Log2 = 0;
            while (Count > 1)
            {
                Count >>= 1;
                ++Log2;
            }

            return 2 * Log2;
        }

        template <bool bConstruct, std::random_access_iterator TSrc, std::random_access_iterator TDest, Private::BinaryPredicate<TSrc> TPred>
        void MergeRuns(TSrc Left, TSrc Middle, TSrc Right, TDest Out, TPred& Pred)
        {
            TSrc A = Left;
            TSrc B = Middle;

            while (A != Middle && B != Right)
            {
                // Ties take from the left run, which is what makes the sort stable.
                if (Pred(*B, *A))
                {
                    PlaceMove<bConstruct>(Out, std::move(*B));
                    ++B;
                }
                else
                {
                    PlaceMove<bConstruct>(Out, std::move(*A));
                    ++A;
                }

                ++Out;
            }

            for (; A != Middle; ++A, ++Out)
            {
                PlaceMove<bConstruct>(Out, std::move(*A));
            }

            for (; B != Right; ++B, ++Out)
            {
                PlaceMove<bConstruct>(Out, std::move(*B));
            }
        }
    }

    // Introsort, which runs quicksort on a median of three, heapsort past the depth limit and insertion sort at the end.
    template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    requires std::permutable<TIt>
    constexpr void Sort(TIt First, TIt Last, TPred Pred = {})
    {
        if (Last - First < 2)
        {
            return;
        }

        Private::IntroSortLoop(First, Last, Private::DepthLimitFor<TIt>(Last - First), Pred);
        Private::InsertionSort(First, Last, Pred);
    }

    // Sifts the element at Last - 1 into the heap before it, where the front is the greatest under Pred.
    template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    requires std::permutable<TIt>
    constexpr void PushHeap(TIt First, TIt Last, TPred Pred = {})
    {
        Private::TDiff<TIt> Hole = (Last - First) - 1;
        if (Hole <= 0)
        {
            return;
        }

        Private::TValue<TIt> Value = std::move(First[Hole]);
        while (Hole > 0)
        {
            const Private::TDiff<TIt> Parent = (Hole - 1) / 2;
            if (!Pred(First[Parent], Value))
            {
                break;
            }
            First[Hole] = std::move(First[Parent]);
            Hole = Parent;
        }
        First[Hole] = std::move(Value);
    }

    // Moves the front of the heap to Last - 1 and restores the heap over the rest.
    template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    requires std::permutable<TIt>
    constexpr void PopHeap(TIt First, TIt Last, TPred Pred = {})
    {
        const Private::TDiff<TIt> Count = Last - First;
        if (Count < 2)
        {
            return;
        }

        Private::IterSwap(First, Last - 1);
        Private::SiftDown(First, 0, Count - 1, Pred);
    }

    // Bottom-up merge sort through one heap buffer, skipped for sorted input; keeps equal elements in their original order.
    template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    requires std::permutable<TIt>
    void StableSort(TIt First, TIt Last, TPred Pred = {})
    {
        using FValue = Private::TValue<TIt>;
        using FDiff = Private::TDiff<TIt>;

        const FDiff Count = Last - First;
        if (Count < 2 || IsSorted(First, Last, Pred))
        {
            return;
        }

        constexpr FDiff kRun = 32;
        for (FDiff Begin = 0; Begin < Count; Begin += kRun)
        {
            const FDiff End = (Begin + kRun < Count) ? Begin + kRun : Count;
            Private::InsertionSort(First + Begin, First + End, Pred);
        }

        if (Count <= kRun)
        {
            return;
        }

        FValue* Buffer = static_cast<FValue*>(
            FHeapAllocator::Allocate(sizeof(FValue) * static_cast<size_t>(Count), alignof(FValue)));

        bool bLivesInBuffer = false;
        for (FDiff Width = kRun; Width < Count; Width *= 2)
        {
            for (FDiff Begin = 0; Begin < Count; Begin += 2 * Width)
            {
                const FDiff Middle = (Begin + Width < Count) ? Begin + Width : Count;
                const FDiff End = (Begin + 2 * Width < Count) ? Begin + 2 * Width : Count;

                if (bLivesInBuffer)
                {
                    Private::MergeRuns<false>(Buffer + Begin, Buffer + Middle, Buffer + End, First + Begin, Pred);
                }
                else
                {
                    Private::MergeRuns<true>(First + Begin, First + Middle, First + End, Buffer + Begin, Pred);
                }
            }

            if (bLivesInBuffer)
            {
                for (FDiff Index = 0; Index < Count; ++Index)
                {
                    Buffer[Index].~FValue();
                }
            }

            bLivesInBuffer = !bLivesInBuffer;
        }

        if (bLivesInBuffer)
        {
            for (FDiff Index = 0; Index < Count; ++Index)
            {
                First[Index] = std::move(Buffer[Index]);
                Buffer[Index].~FValue();
            }
        }

        FHeapAllocator::Deallocate(Buffer, sizeof(FValue) * static_cast<size_t>(Count), alignof(FValue));
    }

    // Leaves the element that belongs at Nth in place, everything smaller before it and larger after.
    template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    requires std::permutable<TIt>
    constexpr void NthElement(TIt First, TIt Nth, TIt Last, TPred Pred = {})
    {
        while (Last - First > 3)
        {
            TIt Cut = Private::PartitionAroundMedian(First, Last, Pred);
            if (Cut <= Nth)
            {
                First = Cut;
            }
            else
            {
                Last = Cut;
            }
        }

        Private::InsertionSort(First, Last, Pred);
    }

    // Sorts the smallest Middle - First elements into the front, leaving the rest after them in no order.
    template <std::random_access_iterator TIt, Private::BinaryPredicate<TIt> TPred = FLess>
    requires std::permutable<TIt>
    constexpr void PartialSort(TIt First, TIt Middle, TIt Last, TPred Pred = {})
    {
        if (Middle != Last)
        {
            NthElement(First, Middle, Last, Pred);
        }
        Sort(First, Middle, Pred);
    }

    // Moves everything Pred accepts to the front, keeping relative order on both sides.
    template <std::random_access_iterator TIt, Private::UnaryPredicate<TIt> TPred>
    requires std::permutable<TIt>
    TIt StablePartition(TIt First, TIt Last, TPred Pred)
    {
        using FValue = Private::TValue<TIt>;
        using FDiff = Private::TDiff<TIt>;

        const FDiff Count = Last - First;
        if (Count == 0)
        {
            return First;
        }

        FValue* Buffer = static_cast<FValue*>(
            FHeapAllocator::Allocate(sizeof(FValue) * static_cast<size_t>(Count), alignof(FValue)));

        FDiff Rejected = 0;
        TIt Out = First;
        for (TIt It = First; It != Last; ++It)
        {
            if (Pred(*It))
            {
                if (Out != It)
                {
                    *Out = std::move(*It);
                }

                ++Out;
            }
            else
            {
                Memory::ConstructAt(Buffer + Rejected, std::move(*It));
                ++Rejected;
            }
        }

        for (FDiff Index = 0; Index < Rejected; ++Index, ++Out)
        {
            *Out = std::move(Buffer[Index]);
            Buffer[Index].~FValue();
        }

        FHeapAllocator::Deallocate(Buffer, sizeof(FValue) * static_cast<size_t>(Count), alignof(FValue));
        return First + (Count - Rejected);
    }

    // Range overloads, each taking a member pointer wherever it takes a predicate or projection.

    template <Private::Range TRange, typename T, typename TProj = FIdentity>
    requires Private::ProjectsComparableTo<TProj, Private::TIterOf<TRange>, T>
    NODISCARD constexpr auto Find(TRange&& Range, const T& Value, TProj Proj = {})
    {
        return FindIf(Begin(Range), End(Range), Private::EqualsBy(Proj, Value));
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr auto FindIf(TRange&& Range, TPred Pred)
    {
        return FindIf(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr auto FindIfNot(TRange&& Range, TPred Pred)
    {
        return FindIfNot(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, typename T, typename TProj = FIdentity>
    requires Private::ProjectsComparableTo<TProj, Private::TIterOf<TRange>, T>
    NODISCARD constexpr bool Contains(TRange&& Range, const T& Value, TProj Proj = {})
    {
        return Find(Range, Value, Proj) != End(Range);
    }

    template <Private::Range TRange, typename T, typename TProj = FIdentity>
    requires Private::ProjectsComparableTo<TProj, Private::TIterOf<TRange>, T>
    NODISCARD constexpr auto Count(TRange&& Range, const T& Value, TProj Proj = {})
    {
        return CountIf(Begin(Range), End(Range), Private::EqualsBy(Proj, Value));
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr auto CountIf(TRange&& Range, TPred Pred)
    {
        return CountIf(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr bool AllOf(TRange&& Range, TPred Pred)
    {
        return AllOf(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr bool AnyOf(TRange&& Range, TPred Pred)
    {
        return AnyOf(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr bool NoneOf(TRange&& Range, TPred Pred)
    {
        return NoneOf(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, std::invocable<std::iter_reference_t<Private::TIterOf<TRange>>> TFunc>
    constexpr TFunc ForEach(TRange&& Range, TFunc Func)
    {
        for (auto&& Element : Range)
        {
            Private::Project(Func, Element);
        }

        return Func;
    }

    template <Private::Range TRange, typename T>
    requires std::indirectly_writable<Private::TIterOf<TRange>, const T&>
    constexpr void Fill(TRange&& Range, const T& Value)
    {
        Fill(Begin(Range), End(Range), Value);
    }

    template <Private::Range TRange, std::weakly_incrementable T>
    requires std::indirectly_writable<Private::TIterOf<TRange>, const T&>
    constexpr void Iota(TRange&& Range, T Value)
    {
        Iota(Begin(Range), End(Range), Value);
    }

    template <Private::Range TRange, std::weakly_incrementable TOut>
    requires std::indirectly_copyable<Private::TIterOf<TRange>, TOut>
    constexpr TOut Copy(TRange&& Range, TOut Out)
    {
        return Copy(Begin(Range), End(Range), Out);
    }

    template <Private::Range TRange, std::weakly_incrementable TOut, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    requires std::indirectly_copyable<Private::TIterOf<TRange>, TOut>
    constexpr TOut CopyIf(TRange&& Range, TOut Out, TPred Pred)
    {
        return CopyIf(Begin(Range), End(Range), Out, Private::AsPredicate(Pred));
    }

    template <Private::Range TRange, std::weakly_incrementable TOut, std::invocable<std::iter_reference_t<Private::TIterOf<TRange>>> TFunc>
    requires std::indirectly_writable<TOut, std::invoke_result_t<TFunc&, std::iter_reference_t<Private::TIterOf<TRange>>>>
    constexpr TOut Transform(TRange&& Range, TOut Out, TFunc Func)
    {
        for (auto&& Element : Range)
        {
            *Out = Private::Project(Func, Element);
            ++Out;
        }

        return Out;
    }

    template <Private::Range TRange, typename T>
    requires Private::ComparableTo<Private::TIterOf<TRange>, T> && std::indirectly_writable<Private::TIterOf<TRange>, const T&>
    constexpr void Replace(TRange&& Range, const T& Old, const T& New)
    {
        Replace(Begin(Range), End(Range), Old, New);
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred, typename T>
    requires std::indirectly_writable<Private::TIterOf<TRange>, const T&>
    constexpr void ReplaceIf(TRange&& Range, TPred Pred, const T& New)
    {
        ReplaceIf(Begin(Range), End(Range), Private::AsPredicate(Pred), New);
    }

    template <Private::Range TRange>
    requires std::bidirectional_iterator<Private::TIterOf<TRange>>
    constexpr void Reverse(TRange&& Range)
    {
        Reverse(Begin(Range), End(Range));
    }

    template <Private::Range TRange, typename T>
    requires Private::ComparableTo<Private::TIterOf<TRange>, T>
    constexpr auto Remove(TRange&& Range, const T& Value)
    {
        return Remove(Begin(Range), End(Range), Value);
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    constexpr auto RemoveIf(TRange&& Range, TPred Pred)
    {
        return RemoveIf(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TRange>
    requires std::permutable<Private::TIterOf<TRange>>
    constexpr auto Unique(TRange&& Range)
    {
        return Unique(Begin(Range), End(Range));
    }

    template <Private::Range TRange, Private::BinaryPredicate<Private::TIterOf<TRange>> TEqual>
    constexpr auto Unique(TRange&& Range, TEqual AreEqual)
    {
        return Unique(Begin(Range), End(Range), AreEqual);
    }

    template <Private::Range TRange, Private::BinaryPredicate<Private::TIterOf<TRange>> TPred = FLess>
    NODISCARD constexpr auto MinElement(TRange&& Range, TPred Pred = {})
    {
        return MinElement(Begin(Range), End(Range), Pred);
    }

    template <Private::Range TRange, Private::BinaryPredicate<Private::TIterOf<TRange>> TPred = FLess>
    NODISCARD constexpr auto MaxElement(TRange&& Range, TPred Pred = {})
    {
        return MaxElement(Begin(Range), End(Range), Pred);
    }

    template <Private::Range TRange, typename T, typename TPred = FLess>
    requires std::predicate<TPred&, std::iter_reference_t<Private::TIterOf<TRange>>, const T&>
    NODISCARD constexpr auto LowerBound(TRange&& Range, const T& Value, TPred Pred = {})
    {
        return LowerBound(Begin(Range), End(Range), Value, Pred);
    }

    template <Private::Range TRange, typename T, typename TPred = FLess>
    requires std::predicate<TPred&, const T&, std::iter_reference_t<Private::TIterOf<TRange>>>
    NODISCARD constexpr auto UpperBound(TRange&& Range, const T& Value, TPred Pred = {})
    {
        return UpperBound(Begin(Range), End(Range), Value, Pred);
    }

    template <Private::Range TRange, typename T, typename TPred = FLess>
    requires std::predicate<TPred&, std::iter_reference_t<Private::TIterOf<TRange>>, const T&> && std::predicate<TPred&, const T&, std::iter_reference_t<Private::TIterOf<TRange>>>
    NODISCARD constexpr bool BinarySearch(TRange&& Range, const T& Value, TPred Pred = {})
    {
        return BinarySearch(Begin(Range), End(Range), Value, Pred);
    }

    template <Private::Range TRange, Private::BinaryPredicate<Private::TIterOf<TRange>> TPred = FLess>
    NODISCARD constexpr bool IsSorted(TRange&& Range, TPred Pred = {})
    {
        return IsSorted(Begin(Range), End(Range), Pred);
    }

    template <Private::Range TRange, Private::BinaryPredicate<Private::TIterOf<TRange>> TPred = FLess>
    constexpr void Sort(TRange&& Range, TPred Pred = {})
    {
        Sort(Begin(Range), End(Range), Pred);
    }

    template <Private::Range TRange, Private::BinaryPredicate<Private::TIterOf<TRange>> TPred = FLess>
    void StableSort(TRange&& Range, TPred Pred = {})
    {
        StableSort(Begin(Range), End(Range), Pred);
    }

    namespace Private
    {
        template <uint32 DigitBits, typename T, typename TKeyOf>
        void RadixSortDigits(T* Values, T* Scratch, uint64 Count, TKeyOf& KeyOf, uint32* Offsets)
        {
            constexpr uint32 kBuckets = 1u << DigitBits;
            T* Source = Values;
            T* Target = Scratch;
            for (uint32 Shift = 0; Shift < 64; Shift += DigitBits)
            {
                for (uint32 Bucket = 0; Bucket < kBuckets; ++Bucket)
                {
                    Offsets[Bucket] = 0;
                }
                for (uint64 Index = 0; Index < Count; ++Index)
                {
                    ++Offsets[(KeyOf(Source[Index]) >> Shift) & (kBuckets - 1u)];
                }
                // A digit every key shares moves nothing.
                if (Offsets[(KeyOf(Source[0]) >> Shift) & (kBuckets - 1u)] == Count)
                {
                    continue;
                }
                uint32 Running = 0;
                for (uint32 Bucket = 0; Bucket < kBuckets; ++Bucket)
                {
                    const uint32 Size = Offsets[Bucket];
                    Offsets[Bucket]   = Running;
                    Running          += Size;
                }
                for (uint64 Index = 0; Index < Count; ++Index)
                {
                    Target[Offsets[(KeyOf(Source[Index]) >> Shift) & (kBuckets - 1u)]++] = Source[Index];
                }
                T* Swap = Source;
                Source  = Target;
                Target  = Swap;
            }
            if (Source != Values)
            {
                for (uint64 Index = 0; Index < Count; ++Index)
                {
                    Values[Index] = Source[Index];
                }
            }
        }
    }

    // Ascending by a uint64 key through Scratch, stable, and linear where a comparing sort is not.
    template <typename T, typename TKeyOf>
    requires std::is_invocable_r_v<uint64, TKeyOf&, const T&>
    void RadixSort(T* Values, T* Scratch, uint64 Count, TKeyOf KeyOf)
    {
        if (Count < 2)
        {
            return;
        }

        // Clearing and summing a 16 bit table costs a fixed half million steps, which only pays off once the extra 8 bit passes cost more.
        constexpr uint32 kWideBuckets = 1u << 16;
        if (Count < kWideBuckets)
        {
            uint32 Offsets[1u << 8];
            Private::RadixSortDigits<8>(Values, Scratch, Count, KeyOf, Offsets);
            return;
        }

        uint32* Offsets = new uint32[kWideBuckets];
        Private::RadixSortDigits<16>(Values, Scratch, Count, KeyOf, Offsets);
        delete[] Offsets;
    }

    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    auto StablePartition(TRange&& Range, TPred Pred)
    {
        return StablePartition(Begin(Range), End(Range), Private::AsPredicate(Pred));
    }

    template <Private::Range TLeft, Private::Range TRight>
    requires Private::ComparableTo<Private::TIterOf<TLeft>, std::iter_value_t<Private::TIterOf<TRight>>>
    NODISCARD constexpr bool Equal(TLeft&& Left, TRight&& Right)
    {
        auto First1 = Begin(Left);
        auto First2 = Begin(Right);
        const auto Last1 = End(Left);
        const auto Last2 = End(Right);

        for (; First1 != Last1 && First2 != Last2; ++First1, ++First2)
        {
            if (!(*First1 == *First2))
            {
                return false;
            }
        }

        return First1 == Last1 && First2 == Last2;
    }

    // Position of the first element whose projection equals Value, or Constants::kIndexNone.
    template <Private::Range TRange, typename T, typename TProj = FIdentity>
    requires Private::ProjectsComparableTo<TProj, Private::TIterOf<TRange>, T>
    NODISCARD constexpr int32 IndexOf(TRange&& Range, const T& Value, TProj Proj = {})
    {
        int32 Index = 0;
        for (auto&& Element : Range)
        {
            if (Private::Project(Proj, Element) == Value)
            {
                return Index;
            }

            ++Index;
        }

        return Constants::kIndexNone;
    }

    // Position of the first element satisfying Pred, or Constants::kIndexNone.
    template <Private::Range TRange, Private::UnaryPredicate<Private::TIterOf<TRange>> TPred>
    NODISCARD constexpr int32 IndexOfIf(TRange&& Range, TPred Pred)
    {
        int32 Index = 0;
        for (auto&& Element : Range)
        {
            if (Private::Project(Pred, Element))
            {
                return Index;
            }

            ++Index;
        }

        return Constants::kIndexNone;
    }

    // Left fold over the projected elements, seeded with Init.
    template <std::input_iterator TIt, typename T, typename TProj = FIdentity>
    requires Private::FoldsInto<TProj, TIt, T>
    NODISCARD constexpr T Accumulate(TIt First, TIt Last, T Init, TProj Proj = {})
    {
        for (; First != Last; ++First)
        {
            Init = std::move(Init) + Private::Project(Proj, *First);
        }

        return Init;
    }

    template <Private::Range TRange, typename T, typename TProj = FIdentity>
    requires Private::FoldsInto<TProj, Private::TIterOf<TRange>, T>
    NODISCARD constexpr T Accumulate(TRange&& Range, T Init, TProj Proj = {})
    {
        return Accumulate(Begin(Range), End(Range), std::move(Init), Proj);
    }

    // Sum of the projected elements, from a value-initialized accumulator.
    template <Private::Range TRange, typename TProj = FIdentity>
    requires std::invocable<TProj&, std::iter_reference_t<Private::TIterOf<TRange>>>
    NODISCARD constexpr auto Sum(TRange&& Range, TProj Proj = {})
    {
        using FAccumulator = std::decay_t<decltype(Private::Project(Proj, *Begin(Range)))>;
        return Accumulate(Range, FAccumulator{}, Proj);
    }
}
