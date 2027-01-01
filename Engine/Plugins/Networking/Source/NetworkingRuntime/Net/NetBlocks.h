#pragma once

#include <atomic>

#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Memory/SmartPtr.h"
#include "Net/NetReplicationGraph.h"

namespace Lumina
{
    // Poses written together, which a datagram takes whole or not at all.
    struct FNetPoseRun
    {
        int32 End   = 0; // in the bytes of its block
        int32 Count = 0;
    };

    // The poses in one group that are news to everyone who was last told of it at the same time.
    struct FNetPoseBlock
    {
        struct FKey
        {
            uint32      Group     = 0;
            ENetLODTier Tier      = ENetLODTier::Near;
            uint32      Since     = 0; // FNetWatch::Since
            uint32      RestSince = 0; // FNetWatch::RestSince

            bool operator==(const FKey&) const = default;
        };

        FKey                 Key;
        FNetPoseBlock*       Next = nullptr; // another of the same group
        TVector<uint8>       Bytes;
        TVector<FNetPoseRun> Runs;

        void Empty()
        {
            Bytes.Reset();
            Runs.Reset();
        }
    };

    // One entity's spawn, or everything that changed about it since some change.
    struct FNetStateBlock
    {
        struct FKey
        {
            uint32        Record = 0;
            uint32        Since  = 0;
            ENetRecipient To     = ENetRecipient::Anyone;
            bool          bSpawn = false;

            bool operator==(const FKey&) const = default;
        };

        FKey            Key;
        FNetStateBlock* Next       = nullptr; // another of the same record
        bool            bByItself  = false;   // of a spawn, that some client does not get its carrier along with it
        TVector<uint8>  Bytes;

        void Empty()
        {
            Bytes.Reset();
            bByItself = false;
        }
    };

    // What is written once a tick for every client that is sent the same. Any worker may ask for a block, and whoever asks first makes it.
    template<typename TBlock>
    class TNetBlocks
    {
    public:

        using FKey = typename TBlock::FKey;

        void Prepare(uint32 NumThreads)
        {
            if (static_cast<uint32>(Lanes.Num()) < NumThreads)
            {
                Lanes.SetNum(static_cast<int32>(NumThreads));
            }
        }

        // Head is where the blocks of whatever Key names are listed.
        TBlock& Ask(TBlock*& Head, uint32 Thread, const FKey& Key)
        {
            std::atomic_ref<TBlock*> Listed(Head);
            TBlock* First = Listed.load(std::memory_order_acquire);
            if (TBlock* Found = Find(First, nullptr, Key))
            {
                return *Found;
            }

            FLane& Lane = Lanes[static_cast<int32>(Thread)];
            if (Lane.Used == Lane.Blocks.Num())
            {
                Lane.Blocks.Add(MakeUnique<TBlock>());
            }
            TBlock& Made = *Lane.Blocks[Lane.Used];
            Made.Empty();
            Made.Key = Key;
            for (;;)
            {
                const TBlock* const Searched = First;
                Made.Next = First;
                if (Listed.compare_exchange_weak(First, &Made, std::memory_order_acq_rel, std::memory_order_acquire))
                {
                    ++Lane.Used;
                    return Made;
                }
                if (TBlock* Found = Find(First, Searched, Key))
                {
                    return *Found;
                }
            }
        }

        // Everything that was asked for, once nobody asks any more.
        const TVector<TBlock*>& Asked()
        {
            All.Reset();
            for (FLane& Lane : Lanes)
            {
                for (int32 Index = 0; Index < Lane.Used; ++Index) { All.Add(Lane.Blocks[Index].get()); }
            }
            return All;
        }

        // Keeps their memory for the next tick. HeadOf finds where a block is listed, as Ask was told.
        template<typename TFunc>
        void Forget(TFunc&& HeadOf)
        {
            for (FLane& Lane : Lanes)
            {
                for (int32 Index = 0; Index < Lane.Used; ++Index) { HeadOf(Lane.Blocks[Index]->Key) = nullptr; }
                Lane.Used = 0;
            }
        }

    private:

        struct alignas(64) FLane
        {
            TVector<TUniquePtr<TBlock>> Blocks;
            int32                       Used = 0;
        };

        static TBlock* Find(TBlock* From, const TBlock* Until, const FKey& Key)
        {
            while (From != Until && !(From->Key == Key))
            {
                From = From->Next;
            }
            return From != Until ? From : nullptr;
        }

        TVector<FLane>   Lanes; // per worker
        TVector<TBlock*> All;
    };
}
