#include "RuntimePCH.h"
#include "DebugDrawRenderer.h"

#include "Renderer/RHICore.h"

namespace Lumina
{
    namespace
    {
        // Buffers start this small for a stream that draws anything, and never pass the cap.
        constexpr uint64 kMinSlotBytes = 64ull * 1024ull;
        constexpr uint64 kMaxSlotBytes = 64ull * 1024ull * 1024ull;

        // A stream with nothing to draw for this long gives its memory back as each slot comes around.
        constexpr uint32 kReleaseAfterIdleFrames = 600;

        // A buffer four times what it needs for this long shrinks.
        constexpr uint32 kShrinkAfterFrames = 240;

        // Every element starts each 16 bytes with a float3 position, and an infinite x makes the GPU skip it.
        void PadElements(uint8* Elements, uint32 Count, uint32 Stride)
        {
            const float Infinity = TNumericLimits<float>::Infinity();
            const uint64 Bytes = (uint64)Count * Stride;
            for (uint64 Offset = 0; Offset < Bytes; Offset += 16u)
            {
                Memory::Memcpy(Elements + Offset, &Infinity, sizeof(float));
            }
        }

        template<typename T>
        void KeepAlive(TVector<uint8>& Elements, TVector<float>& Remaining, uint32 Stride, float DeltaTime, T&& Append)
        {
            int32 Write = 0;
            for (int32 Read = 0; Read < Remaining.Num(); ++Read)
            {
                const float Left = Remaining[Read] - DeltaTime;
                if (Left <= 0.0f)
                {
                    continue;
                }
                if (Write != Read)
                {
                    Memory::Memcpy(Elements.GetData() + (uint64)Write * Stride, Elements.GetData() + (uint64)Read * Stride, Stride);
                }
                Remaining[Write++] = Left;
            }
            Remaining.SetNum(Write);
            Elements.SetNum((int32)(Write * Stride));
            Append();
        }
    }

    void FDebugDrawRenderer::FFrame::Reset()
    {
        for (FStreamRange& Range : Streams)
        {
            Range = {};
        }
        Spill.Reset();
        Text.Reset();
    }

    bool FDebugDrawRenderer::FFrame::HasGeometry() const
    {
        for (const FStreamRange& Range : Streams)
        {
            if (Range.Count > 0 || Range.SpillCount > 0)
            {
                return true;
            }
        }
        return false;
    }

    uint32 FDebugDrawRenderer::GetStride(uint32 Stream)
    {
        if (Stream < kTriangleBase)
        {
            return sizeof(FSimpleElementVertex) * 2u;
        }
        if (Stream < kWireBase)
        {
            return sizeof(FSimpleElementVertex) * 3u;
        }
        return sizeof(FDebugShapeInstance);
    }

    FDebugDrawRenderer::FDebugDrawRenderer()
    {
        // One reservation per addressable thread, so GetThreadSlot() is always in range.
        NumThreadSlots = Jobs::GetNumThreadSlots();
        ReservationStorage.SetNum((int32)(kNumStreams * NumThreadSlots));
        TextSlots.SetNum(NumThreadSlots);

        for (uint32 Index = 0; Index < kNumStreams; ++Index)
        {
            FStream& Stream = Streams[Index];
            Stream.Stride = GetStride(Index);
            Stream.ReservationElements = Math::Max(1u, kReservationBytes / Stream.Stride);
            Stream.Reservations = ReservationStorage.GetData() + (uint64)Index * NumThreadSlots;
        }
    }

    FDebugDrawRenderer::~FDebugDrawRenderer() = default;

    void FDebugDrawRenderer::BeginFrame()
    {
        CurrentSlot = (CurrentSlot + 1) % kSlots;
        bAcceptsSpill.store(true, std::memory_order_relaxed);

        const uint32 ThreadSlot = Jobs::GetThreadSlot();

        for (FStream& Stream : Streams)
        {
            SizeSlot(Stream, CurrentSlot);

            Stream.Host     = reinterpret_cast<uint8*>(Stream.SlotMemory[CurrentSlot].Cpu);
            Stream.Gpu      = Stream.SlotMemory[CurrentSlot].Gpu;
            Stream.Capacity = Stream.SlotCapacity[CurrentSlot];
            Stream.Cursor.store(0, std::memory_order_relaxed);
            Stream.Allocated = 0;

            for (uint32 Thread = 0; Thread < NumThreadSlots; ++Thread)
            {
                FReservation& Reservation = Stream.Reservations[Thread];
                Reservation.Write      = nullptr;
                Reservation.Remaining  = 0;
                Reservation.bExhausted = false;
            }

            Stream.bOpen.store(true, std::memory_order_release);

            const uint32 RetainedCount = (uint32)Stream.RetainedRemaining.Num();
            if (RetainedCount > 0 && ThreadSlot < NumThreadSlots)
            {
                void* Destination = Reserve(Stream, RetainedCount);
                if (Destination == nullptr)
                {
                    Destination = AllocSpill(Stream, Stream.Reservations[ThreadSlot], RetainedCount);
                }
                if (Destination != nullptr)
                {
                    Memory::Memcpy(Destination, Stream.Retained.GetData(), (uint64)RetainedCount * Stream.Stride);
                }
            }
        }
    }

    void FDebugDrawRenderer::Snapshot(float DeltaTime, FFrame& Out)
    {
        Out.Reset();

        FStats Stats;

        for (uint32 Index = 0; Index < kNumStreams; ++Index)
        {
            FStream& Stream = Streams[Index];
            RetireStream(Stream);

            FStreamRange& Range = Out.Streams[Index];
            Range.Elements = Stream.Allocated > 0 ? Stream.Gpu : 0;
            Range.Count    = Stream.Allocated;
            Range.SpillOffset = (uint32)Out.Spill.Num();

            uint64 SpillBytes = 0;
            for (uint32 Thread = 0; Thread < NumThreadSlots; ++Thread)
            {
                TVector<uint8>& Spill = Stream.Reservations[Thread].Spill;
                if (!Spill.IsEmpty())
                {
                    Out.Spill.Append(Spill.GetData(), Spill.Num());
                    SpillBytes += (uint64)Spill.Num();
                    Spill.Reset();
                }
            }
            Range.SpillCount = (uint32)(SpillBytes / Stream.Stride);

            const uint64 Demand = (uint64)Stream.Allocated + Range.SpillCount;
            Stream.LastDemand = (uint32)Math::Min<uint64>(Demand, kMaxSlotBytes / Stream.Stride);

            FoldRetained(Stream, DeltaTime);

            Stats.MappedBytes   += (uint64)Stream.Allocated * Stream.Stride;
            Stats.SpilledBytes  += SpillBytes;
            Stats.RetainedBytes += (uint64)Stream.Retained.Num();
            Stats.Elements      += Stream.Allocated + Range.SpillCount;
        }

        FoldRetainedText(DeltaTime, Out.Text);
        LastStats = Stats;
    }

    void FDebugDrawRenderer::CloseFrame()
    {
        bAcceptsSpill.store(false, std::memory_order_relaxed);

        for (FStream& Stream : Streams)
        {
            RetireStream(Stream);
            for (uint32 Thread = 0; Thread < NumThreadSlots; ++Thread)
            {
                Stream.Reservations[Thread].Spill.Reset();
            }
        }

        for (FTextSlot& Slot : TextSlots)
        {
            Slot.Lines.Reset();
        }
    }

    void* FDebugDrawRenderer::AllocSlow(FStream& Stream, FReservation& Reservation, uint32 Count)
    {
        if (Count == 0)
        {
            return nullptr;
        }

        if (!Stream.bOpen.load(std::memory_order_acquire))
        {
            return AllocSpill(Stream, Reservation, Count);
        }

        // A run this large gets its own range rather than wasting most of a reservation.
        if (Count * 2u >= Stream.ReservationElements)
        {
            if (uint8* Block = Reserve(Stream, Count))
            {
                return Block;
            }
            return AllocSpill(Stream, Reservation, Count);
        }

        if (!Reservation.bExhausted)
        {
            if (Reservation.Remaining > 0)
            {
                PadElements(Reservation.Write, Reservation.Remaining, Stream.Stride);
            }

            if (uint8* Block = Reserve(Stream, Stream.ReservationElements))
            {
                Reservation.Write     = Block + (uint64)Count * Stream.Stride;
                Reservation.Remaining = Stream.ReservationElements - Count;
                return Block;
            }

            Reservation.bExhausted = true;
            Reservation.Write      = nullptr;
            Reservation.Remaining  = 0;
        }

        return AllocSpill(Stream, Reservation, Count);
    }

    uint8* FDebugDrawRenderer::Reserve(FStream& Stream, uint32 Count)
    {
        if (!Stream.bOpen.load(std::memory_order_acquire) || Stream.Host == nullptr)
        {
            return nullptr;
        }

        const uint32 Base = Stream.Cursor.fetch_add(Count, std::memory_order_relaxed);
        if ((uint64)Base + Count > Stream.Capacity)
        {
            Stream.Cursor.fetch_sub(Count, std::memory_order_relaxed);
            return nullptr;
        }

        return Stream.Host + (uint64)Base * Stream.Stride;
    }

    void* FDebugDrawRenderer::AllocSpill(FStream& Stream, FReservation& Reservation, uint32 Count)
    {
        if (!bAcceptsSpill.load(std::memory_order_relaxed))
        {
            return nullptr;
        }

        const uint64 Bytes = (uint64)Count * Stream.Stride;
        if ((uint64)Reservation.Spill.Num() + Bytes > kMaxSpillBytesPerThread)
        {
            return nullptr;
        }

        const int32 Offset = Reservation.Spill.AddUninitialized((int32)Bytes);
        return Reservation.Spill.GetData() + Offset;
    }

    void FDebugDrawRenderer::Retain(uint32 StreamIndex, const void* Elements, uint32 Count, float Duration)
    {
        if (Duration <= 0.0f || Elements == nullptr || Count == 0)
        {
            return;
        }

        const uint32 ThreadSlot = Jobs::GetThreadSlot();
        if (ThreadSlot >= NumThreadSlots)
        {
            return;
        }

        FStream& Stream = Streams[StreamIndex];
        FReservation& Reservation = Stream.Reservations[ThreadSlot];
        Reservation.RetainedElements.Append(static_cast<const uint8*>(Elements), (int32)(Count * Stream.Stride));
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            Reservation.RetainedDurations.Add(Duration);
        }
    }

    void FDebugDrawRenderer::AddText(FDebugTextLine&& Line, float Duration)
    {
        const uint32 ThreadSlot = Jobs::GetThreadSlot();
        if (ThreadSlot >= NumThreadSlots || !bAcceptsSpill.load(std::memory_order_relaxed))
        {
            return;
        }

        FTextSlot& Slot = TextSlots[ThreadSlot];
        if (Duration > 0.0f)
        {
            Slot.RetainedLines.Add(Line);
            Slot.RetainedDurations.Add(Duration);
        }
        Slot.Lines.Add(Move(Line));
    }

    void FDebugDrawRenderer::RetireStream(FStream& Stream)
    {
        Stream.bOpen.store(false, std::memory_order_release);
        Stream.Allocated = Math::Min(Stream.Cursor.load(std::memory_order_acquire), Stream.Capacity);

        for (uint32 Thread = 0; Thread < NumThreadSlots; ++Thread)
        {
            FReservation& Reservation = Stream.Reservations[Thread];
            if (Reservation.Remaining > 0)
            {
                PadElements(Reservation.Write, Reservation.Remaining, Stream.Stride);
            }
            Reservation.Write      = nullptr;
            Reservation.Remaining  = 0;
            Reservation.bExhausted = false;
        }
    }

    void FDebugDrawRenderer::FoldRetained(FStream& Stream, float DeltaTime)
    {
        KeepAlive(Stream.Retained, Stream.RetainedRemaining, Stream.Stride, DeltaTime, [&]
        {
            for (uint32 Thread = 0; Thread < NumThreadSlots; ++Thread)
            {
                FReservation& Reservation = Stream.Reservations[Thread];
                for (int32 Index = 0; Index < Reservation.RetainedDurations.Num(); ++Index)
                {
                    const float Left = Reservation.RetainedDurations[Index] - DeltaTime;
                    if (Left > 0.0f)
                    {
                        Stream.Retained.Append(Reservation.RetainedElements.GetData() + (uint64)Index * Stream.Stride, Stream.Stride);
                        Stream.RetainedRemaining.Add(Left);
                    }
                }
                Reservation.RetainedElements.Reset();
                Reservation.RetainedDurations.Reset();
            }
        });
    }

    void FDebugDrawRenderer::FoldRetainedText(float DeltaTime, TVector<FDebugTextLine>& Out)
    {
        for (FTextSlot& Slot : TextSlots)
        {
            Out.Append(Move(Slot.Lines));
            Slot.Lines.Reset();
        }
        Out.Append(RetainedText);

        int32 Write = 0;
        for (int32 Read = 0; Read < RetainedTextRemaining.Num(); ++Read)
        {
            const float Left = RetainedTextRemaining[Read] - DeltaTime;
            if (Left <= 0.0f)
            {
                continue;
            }
            if (Write != Read)
            {
                RetainedText[Write] = Move(RetainedText[Read]);
            }
            RetainedTextRemaining[Write++] = Left;
        }
        RetainedText.SetNum(Write);
        RetainedTextRemaining.SetNum(Write);

        for (FTextSlot& Slot : TextSlots)
        {
            for (int32 Index = 0; Index < Slot.RetainedLines.Num(); ++Index)
            {
                const float Left = Slot.RetainedDurations[Index] - DeltaTime;
                if (Left > 0.0f)
                {
                    RetainedText.Add(Move(Slot.RetainedLines[Index]));
                    RetainedTextRemaining.Add(Left);
                }
            }
            Slot.RetainedLines.Reset();
            Slot.RetainedDurations.Reset();
        }
    }

    void FDebugDrawRenderer::SizeSlot(FStream& Stream, uint32 Slot)
    {
        const uint32 MinElements = (uint32)Math::Max<uint64>(1ull, kMinSlotBytes / Stream.Stride);
        const uint32 MaxElements = (uint32)(kMaxSlotBytes / Stream.Stride);
        const uint32 Demand      = Math::Max(Stream.LastDemand, (uint32)Stream.RetainedRemaining.Num());

        uint32 Needed = 0;
        if (Demand > 0)
        {
            Stream.IdleFrames = 0;
            Needed = Math::Clamp(Demand + Demand / 2u, MinElements, MaxElements);
        }
        else if (++Stream.IdleFrames < kReleaseAfterIdleFrames)
        {
            Needed = Stream.SlotCapacity[Slot];
        }

        uint32& Capacity = Stream.SlotCapacity[Slot];
        const bool bGrow   = Needed > Capacity;
        const bool bRelease = Needed == 0 && Capacity > 0;
        bool bShrink = false;
        if (!bGrow && Needed > 0 && Needed * 4u < Capacity && Capacity > MinElements)
        {
            bShrink = ++Stream.SlotLowUsage[Slot] >= kShrinkAfterFrames;
        }
        else
        {
            Stream.SlotLowUsage[Slot] = 0;
        }

        if (!bGrow && !bRelease && !bShrink)
        {
            return;
        }

        Stream.SlotMemory[Slot].Release();
        Capacity = 0;
        Stream.SlotLowUsage[Slot] = 0;
        if (bRelease)
        {
            return;
        }

        const uint32 Target = bShrink ? Math::Max(Needed, MinElements) : Needed;
        const uint64 Bytes = (uint64)Target * Stream.Stride;
        RHI::FUniqueGPUAllocation Memory = RHI::Malloc(Bytes, RHI::kDefaultAlign, RHI::EMemoryType::CPUWrite);
        if (Memory.Gpu == 0)
        {
            if (!Stream.bReportedAllocFailure)
            {
                LOG_WARN("DebugDraw: {} KiB CPU-visible allocation failed, the stream spills to the transient ring until one succeeds.", Bytes / 1024);
                Stream.bReportedAllocFailure = true;
            }
            return;
        }
        Stream.bReportedAllocFailure = false;

        RHI::SetDebugName(Memory.Gpu, "DebugDraw.Stream");
        Stream.SlotMemory[Slot] = Move(Memory);
        Capacity = Target;
    }
}
