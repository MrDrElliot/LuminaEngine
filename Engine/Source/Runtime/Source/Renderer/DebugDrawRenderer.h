#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Templates/Optional.h"
#include "Core/Threading/Atomic.h"
#include "Renderer/RHI.h"
#include "Renderer/Vertex.h"
#include "TaskSystem/Fork/ForkRuntime.h"
#include "World/DebugDrawTypes.h"

namespace Lumina
{
    // Wire shapes the GPU builds from one instance, in the order DebugShapes.slang numbers them.
    enum class EDebugWireShape : uint8
    {
        Line,
        Box,
        Sphere,
        Circle,
        Cylinder,
        Cone,
        Capsule,
        Arrow,
        Point,
        Count,
    };

    // Solid shapes the GPU builds from one instance, in the order DebugShapes.slang numbers them.
    enum class EDebugSolidShape : uint8
    {
        Box,
        Sphere,
        Cylinder,
        Cone,
        Capsule,
        Disc,
        Arrow,
        Count,
    };

    // One shape as the GPU reads it, matching FDebugShape in DebugShapes.slang. The axes hold rotation and scale.
    struct FDebugShapeInstance
    {
        FVector3 Position;
        uint32   Color;
        FVector3 AxisX;
        float    Param0;
        FVector3 AxisY;
        float    Param1;
        FVector3 AxisZ;
        float    Thickness;
    };
    static_assert(sizeof(FDebugShapeInstance) == 64, "FDebugShapeInstance must match FDebugShape in DebugShapes.slang.");

    // One text label, stacked in the corner unless it has a Location.
    struct FDebugTextLine
    {
        FString              Text;
        FVector4             Color = FVector4(1.0f);
        TOptional<FVector3>  Location;
        // Multiplies the text's size, which for a located label already shrinks with distance.
        float                Scale = 1.0f;
        // Draws a dark panel behind the text so it reads over any scene.
        bool                 bBackground = false;
    };

    // Lock-free debug geometry for one render scene, written by any thread straight into memory the GPU reads.
    class RUNTIME_API FDebugDrawRenderer
    {
    public:

        enum EDepth : uint8
        {
            DepthTested = 0,
            XRay        = 1,
            NumDepths   = 2,
        };

        static constexpr uint32 kNumFillModes      = 3;
        static constexpr uint32 kNumLineStreams    = NumDepths;
        static constexpr uint32 kNumTriangleStreams = kNumFillModes;
        static constexpr uint32 kNumWireStreams    = (uint32)EDebugWireShape::Count * NumDepths * 2u;
        static constexpr uint32 kNumSolidStreams   = (uint32)EDebugSolidShape::Count * kNumFillModes;

        static constexpr uint32 kTriangleBase = kNumLineStreams;
        static constexpr uint32 kWireBase     = kTriangleBase + kNumTriangleStreams;
        static constexpr uint32 kSolidBase    = kWireBase + kNumWireStreams;
        static constexpr uint32 kNumStreams   = kSolidBase + kNumSolidStreams;

        static constexpr uint32 kSlots = RHI::kFramesInFlight + 2;

        static constexpr uint32 LineStream(EDepth Depth) { return (uint32)Depth; }
        static constexpr uint32 TriangleStream(EDebugFillMode Mode) { return kTriangleBase + (uint32)Mode; }
        static constexpr uint32 WireStream(EDebugWireShape Shape, EDepth Depth, bool bThick)
        {
            return kWireBase + ((uint32)Shape * NumDepths + (uint32)Depth) * 2u + (bThick ? 1u : 0u);
        }
        static constexpr uint32 SolidStream(EDebugSolidShape Shape, EDebugFillMode Mode)
        {
            return kSolidBase + (uint32)Shape * kNumFillModes + (uint32)Mode;
        }

        // Where one stream's elements are this frame, both in the mapped buffer and in the overflow copied up at draw time.
        struct FStreamRange
        {
            RHI::GPUPtr Elements    = 0;
            uint32      Count       = 0;
            uint32      SpillOffset = 0;
            uint32      SpillCount  = 0;
        };

        // Everything one frame draws, moved out at extraction.
        struct FFrame
        {
            FStreamRange             Streams[kNumStreams];
            TVector<uint8>           Spill;
            TVector<FDebugTextLine>  Text;

            void Reset();
            NODISCARD bool HasGeometry() const;
        };

        // Bytes written this frame, retained across frames and spilled past the mapped buffers, for tests and the stats overlay.
        struct FStats
        {
            uint64 MappedBytes   = 0;
            uint64 SpilledBytes  = 0;
            uint64 RetainedBytes = 0;
            uint32 Elements      = 0;
        };

        FDebugDrawRenderer();
        ~FDebugDrawRenderer();

        FDebugDrawRenderer(const FDebugDrawRenderer&) = delete;
        FDebugDrawRenderer& operator=(const FDebugDrawRenderer&) = delete;
        FDebugDrawRenderer(FDebugDrawRenderer&&) = delete;
        FDebugDrawRenderer& operator=(FDebugDrawRenderer&&) = delete;

        // Opens the frame and replays what is still retained.
        void BeginFrame();

        // Closes the frame, ages retained draws by DeltaTime, and hands what was drawn to Out.
        void Snapshot(float DeltaTime, FFrame& Out);

        // For a world that skips this frame, so nothing piles up for a snapshot that will not come.
        void CloseFrame();

        NODISCARD const FStats& GetLastStats() const { return LastStats; }

        static uint32 GetStride(uint32 Stream);

        // For producers that reserved more lines than they end up drawing, since every reserved vertex is read.
        static FSimpleElementVertex MakePadVertex()
        {
            FSimpleElementVertex Pad;
            Pad.Position = FVector3(TNumericLimits<float>::Infinity());
            Pad.Color    = 0u;
            return Pad;
        }

        //~ Producers, safe from any thread.

        // Room for Count elements of Stream, or null when nothing should draw.
        FORCEINLINE void* Alloc(uint32 StreamIndex, uint32 Count)
        {
            FStream& Stream = Streams[StreamIndex];
            const uint32 ThreadSlot = Jobs::GetThreadSlot();
            if (ThreadSlot >= NumThreadSlots)
            {
                return nullptr;
            }

            FReservation& Reservation = Stream.Reservations[ThreadSlot];
            if (Reservation.Remaining >= Count)
            {
                uint8* Out = Reservation.Write;
                Reservation.Write     += (uint64)Count * Stream.Stride;
                Reservation.Remaining -= Count;
                return Out;
            }
            return AllocSlow(Stream, Reservation, Count);
        }

        FORCEINLINE void Line(const FVector3& Start, const FVector3& End, uint32 PackedColor, EDepth Depth = DepthTested)
        {
            if (FSimpleElementVertex* V = AllocLines(1, Depth))
            {
                V[0].Position = Start;
                V[0].Color    = PackedColor;
                V[1].Position = End;
                V[1].Color    = PackedColor;
            }
        }

        FORCEINLINE void Line(const FVector3& Start, const FVector3& End, const FVector4& Color, EDepth Depth = DepthTested)
        {
            Line(Start, End, PackColor(Color), Depth);
        }

        // Two vertices per line.
        FSimpleElementVertex* AllocLines(uint32 LineCount, EDepth Depth = DepthTested)
        {
            return static_cast<FSimpleElementVertex*>(Alloc(LineStream(Depth), LineCount));
        }

        // Three vertices per triangle.
        FSimpleElementVertex* AllocTriangles(uint32 TriangleCount, EDebugFillMode Mode)
        {
            return static_cast<FSimpleElementVertex*>(Alloc(TriangleStream(Mode), TriangleCount));
        }

        // Thickness at or below one pixel draws as hardware lines, wider as anti-aliased strips.
        FDebugShapeInstance* AllocWire(EDebugWireShape Shape, EDepth Depth, float Thickness, uint32 Count = 1)
        {
            return static_cast<FDebugShapeInstance*>(Alloc(WireStream(Shape, Depth, Thickness > 1.0f), Count));
        }

        FDebugShapeInstance* AllocSolid(EDebugSolidShape Shape, EDebugFillMode Mode, uint32 Count = 1)
        {
            return static_cast<FDebugShapeInstance*>(Alloc(SolidStream(Shape, Mode), Count));
        }

        // Keeps a copy of elements just written so they draw again each frame until Duration has passed.
        void Retain(uint32 StreamIndex, const void* Elements, uint32 Count, float Duration);

        void AddText(FDebugTextLine&& Line, float Duration);

    private:

        // Elements one thread takes from a stream at a time, so most writes touch no shared state.
        static constexpr uint32 kReservationBytes = 8u * 1024u;

        // Producers on a thread that is filling its overflow past this many bytes give up, bounding a runaway loop.
        static constexpr uint64 kMaxSpillBytesPerThread = 256ull * 1024ull * 1024ull;

        // Cache-line isolated, since every producing thread writes its own on each draw.
        struct alignas(64) FReservation
        {
            uint8*          Write     = nullptr;
            uint32          Remaining = 0;
            bool            bExhausted = false;

            // What did not fit the mapped buffer, or was drawn while it was closed.
            TVector<uint8>  Spill;

            // Copies of draws with a duration, folded into the stream's retained set at the snapshot.
            TVector<uint8>  RetainedElements;
            TVector<float>  RetainedDurations;
        };

        struct FStream
        {
            FStream() = default;
            FStream(const FStream&) = delete;
            FStream& operator=(const FStream&) = delete;

            uint32                  Stride = 0;
            uint32                  ReservationElements = 0;

            uint8*                  Host     = nullptr;
            RHI::GPUPtr             Gpu      = 0;
            uint32                  Capacity = 0;

            alignas(64) TAtomic<uint32> Cursor{ 0 };
            TAtomic<bool>           bOpen{ false };

            uint32                  Allocated = 0;
            uint32                  LastDemand = 0;
            uint32                  IdleFrames = 0;

            // A process without a GPU fails every allocation, which is worth one line rather than one a frame.
            bool                    bReportedAllocFailure = false;

            FReservation*           Reservations = nullptr;

            // Survivors from earlier frames, replayed into the buffer at each BeginFrame.
            TVector<uint8>          Retained;
            TVector<float>          RetainedRemaining;

            RHI::FUniqueGPUAllocation SlotMemory[kSlots];
            uint32                  SlotCapacity[kSlots] = {};
            uint32                  SlotLowUsage[kSlots] = {};
        };

        struct alignas(64) FTextSlot
        {
            TVector<FDebugTextLine> Lines;
            TVector<FDebugTextLine> RetainedLines;
            TVector<float>          RetainedDurations;
        };

        void* AllocSlow(FStream& Stream, FReservation& Reservation, uint32 Count);
        uint8* Reserve(FStream& Stream, uint32 Count);
        void* AllocSpill(FStream& Stream, FReservation& Reservation, uint32 Count);

        // Closes the window and pads every thread's unused tail so the GPU skips it.
        void RetireStream(FStream& Stream);
        void FoldRetained(FStream& Stream, float DeltaTime);
        void FoldRetainedText(float DeltaTime, TVector<FDebugTextLine>& Out);

        void SizeSlot(FStream& Stream, uint32 Slot);

        FStream                 Streams[kNumStreams];
        TVector<FReservation>   ReservationStorage;
        TVector<FTextSlot>      TextSlots;
        TVector<FDebugTextLine> RetainedText;
        TVector<float>          RetainedTextRemaining;
        uint32                  NumThreadSlots = 0;
        uint32                  CurrentSlot = kSlots - 1;

        // Between a snapshot and the next BeginFrame draws spill for the next frame, until CloseFrame shuts them out.
        TAtomic<bool>           bAcceptsSpill{ true };

        FStats                  LastStats;
    };
}
