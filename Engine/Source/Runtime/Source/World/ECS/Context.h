#pragma once

#include "ComponentType.h"
#include "SparseSet.h"
#include "Memory/Construct.h"
#include "Containers/Vector.h"
#include "Core/Assertions/Assert.h"
#include "Memory/Memory.h"

#include <new>
#include <utility>

namespace Lumina::ECS
{
    // A singleton is a value the context owns, so a reference, a cv-qualified spelling or an array is a call-site mistake.
    template<typename T>
    concept CContextValue = std::is_object_v<T> && !std::is_const_v<T> && !std::is_volatile_v<T> && !std::is_array_v<T>;

    // Per-registry singletons, keyed by the same dense type id the pools use, so a lookup is an array index.
    class FRegistryContext
    {
    public:

        FRegistryContext() = default;

        ~FRegistryContext()
        {
            Reset();
        }

        FRegistryContext(const FRegistryContext&) = delete;
        FRegistryContext& operator = (const FRegistryContext&) = delete;

        FRegistryContext(FRegistryContext&& Other) noexcept
            : Entries(Move(Other.Entries))
        {
            Other.Entries.Reset();
        }

        FRegistryContext& operator = (FRegistryContext&& Other) noexcept
        {
            if (this != &Other)
            {
                Reset();
                Entries = Move(Other.Entries);
                Other.Entries.Reset();
            }
            return *this;
        }

        // Replaces any existing value on a second emplace.
        template<CContextValue T, typename... TArgs>
        T& Emplace(TArgs&&... Args)
        {
            const FComponentTypeID TypeID = GetComponentTypeID<T>();
            FEntry& Entry = AssureEntry(TypeID);

            if (Entry.Data != nullptr)
            {
                DestroyEntry(Entry);
            }

            Entry.Info = &FComponentTypeRegistry::Get().GetInfo(TypeID);
            Entry.Data = Memory::Malloc(sizeof(T), alignof(T));
            Entry.AddedTick = Entry.ChangeTick = FSparseSet::GetChangeTick();
            return *Memory::ConstructAt(static_cast<T*>(Entry.Data), Forward<TArgs>(Args)...);
        }

        // Bevy's resource ticks. A raw Get never stamps, so code outside a system param stamps its writes here.
        template<CContextValue T>
        void MarkChanged() { MarkChangedRaw(GetComponentTypeID<T>()); }

        void MarkChangedRaw(FComponentTypeID TypeID)
        {
            if (TypeID < Entries.Num() && Entries[TypeID].Data != nullptr)
            {
                Entries[TypeID].ChangeTick = FSparseSet::GetChangeTick();
            }
        }

        template<CContextValue T>
        NODISCARD bool HasChangedSince(uint32 Since) const { return HasTickSince(GetComponentTypeID<T>(), Since, &FEntry::ChangeTick); }

        template<CContextValue T>
        NODISCARD bool HasAddedSince(uint32 Since) const { return HasTickSince(GetComponentTypeID<T>(), Since, &FEntry::AddedTick); }

        NODISCARD bool HasChangedSinceRaw(FComponentTypeID TypeID, uint32 Since) const { return HasTickSince(TypeID, Since, &FEntry::ChangeTick); }
        NODISCARD bool HasAddedSinceRaw(FComponentTypeID TypeID, uint32 Since) const { return HasTickSince(TypeID, Since, &FEntry::AddedTick); }

        // The context's part of FRegistry::CheckChangeTicks.
        void CheckChangeTicks(uint32 Now)
        {
            for (FEntry& Entry : Entries)
            {
                Entry.AddedTick = FSparseSet::ClampChangeTick(Entry.AddedTick, Now);
                Entry.ChangeTick = FSparseSet::ClampChangeTick(Entry.ChangeTick, Now);
            }
        }

        template<CContextValue T>
        NODISCARD FORCEINLINE T* Find()
        {
            const FComponentTypeID TypeID = GetComponentTypeID<T>();
            return TypeID < Entries.Num() ? static_cast<T*>(Entries[TypeID].Data) : nullptr;
        }

        template<CContextValue T>
        NODISCARD FORCEINLINE const T* Find() const
        {
            return const_cast<FRegistryContext*>(this)->Find<T>();
        }

        // Undefined unless the singleton is present, which is what TryGetSingleton is for.
        template<CContextValue T>
        NODISCARD FORCEINLINE T& Get()
        {
            T* Value = Find<T>();
            DEBUG_ASSERT(Value != nullptr, "Get on a singleton the registry does not hold");
            return *Value;
        }

        template<CContextValue T>
        NODISCARD FORCEINLINE const T& Get() const
        {
            return const_cast<FRegistryContext*>(this)->Get<T>();
        }

        template<CContextValue T>
        NODISCARD FORCEINLINE bool Contains() const
        {
            return Find<T>() != nullptr;
        }

        template<CContextValue T>
        T& GetOrEmplace()
        {
            if (T* Existing = Find<T>())
            {
                return *Existing;
            }
            return Emplace<T>();
        }

        template<CContextValue T>
        bool Erase()
        {
            const FComponentTypeID TypeID = GetComponentTypeID<T>();
            if (TypeID >= Entries.Num() || Entries[TypeID].Data == nullptr)
            {
                return false;
            }
            DestroyEntry(Entries[TypeID]);
            return true;
        }

        void Reset()
        {
            for (FEntry& Entry : Entries)
            {
                if (Entry.Data != nullptr)
                {
                    DestroyEntry(Entry);
                }
            }
            Entries.Reset();
        }

        void Swap(FRegistryContext& Other) noexcept
        {
            swap(Entries, Other.Entries);
        }

    private:

        struct FEntry
        {
            void* Data = nullptr;
            const FComponentTypeInfo* Info = nullptr;
            uint32 AddedTick = 0;
            uint32 ChangeTick = 0;
        };

        NODISCARD bool HasTickSince(FComponentTypeID TypeID, uint32 Since, uint32 FEntry::* Tick) const
        {
            if (TypeID >= Entries.Num() || Entries[TypeID].Data == nullptr)
            {
                return false;
            }
            const uint32 Now = FSparseSet::GetChangeTick();
            return FSparseSet::IsNewerTick(Entries[TypeID].*Tick, FSparseSet::ClampChangeTick(Since, Now));
        }

        FEntry& AssureEntry(FComponentTypeID TypeID)
        {
            if (TypeID >= Entries.Num())
            {
                Entries.SetNum(TypeID + 1);
            }
            return Entries[TypeID];
        }

        static void DestroyEntry(FEntry& Entry)
        {
            if (Entry.Info != nullptr && Entry.Info->Destruct != nullptr && !Entry.Info->bTriviallyDestructible)
            {
                Entry.Info->Destruct(*Entry.Info, Entry.Data);
            }
            void* Block = Entry.Data;
            Memory::Free(Block);
            Entry.Data = nullptr;
            Entry.Info = nullptr;
        }

        TVector<FEntry> Entries;
    };
}
