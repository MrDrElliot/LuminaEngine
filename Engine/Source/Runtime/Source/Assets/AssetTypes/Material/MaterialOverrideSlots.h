#pragma once

#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Threading/Thread.h"
#include "MaterialParameterOverride.h"

namespace Lumina
{
    class CMaterialInterface;
    struct SMaterialParameter;
    struct FMaterialUniforms;

    namespace MaterialParameterOverrides
    {
        // Writes Override into the block at Param's index, without uploading.
        RUNTIME_API void Apply(const SMaterialParameter& Param, const SMaterialParameterOverride& Override, FMaterialUniforms& Uniforms);
    }

    // Material table slots that draw a base material with some parameters changed, one per distinct change set however many draws share it.
    class FMaterialOverrideSlots final
    {
    public:

        // Held by whatever draws with the slot; the last one released frees it.
        class FHandle
        {
        public:
            FHandle() = default;
            ~FHandle() { Release(); }

            FHandle(const FHandle&) = delete;
            FHandle& operator=(const FHandle&) = delete;
            FHandle(FHandle&& Other) noexcept : Entry(Other.Entry), Slot(Other.Slot) { Other.Forget(); }
            FHandle& operator=(FHandle&& Other) noexcept;

            bool   IsValid() const { return Slot >= 0; }
            int32  GetSlot() const { return Slot; }
            RUNTIME_API void Release();

        private:
            friend class FMaterialOverrideSlots;
            void Forget() { Entry = 0; Slot = -1; }

            uint32 Entry = 0;
            int32  Slot  = -1;
        };

        FMaterialOverrideSlots() = default;
        LE_NO_COPYMOVE(FMaterialOverrideSlots);

        // An invalid handle when Base has no slot of its own or none of Overrides is enabled, so the caller draws Base. A name Base does not declare yet still holds the slot, which a recompile that adds it repacks.
        RUNTIME_API FHandle Acquire(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides);

        // Rewrites Handle's slot in place when it is the only holder, so a value animated every frame keeps one slot. False leaves Handle as it was.
        RUNTIME_API bool Rewrite(FHandle& Handle, CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides);

        // Points Handle at a slot for these values, rewriting its own slot in place when it can and releasing it when nothing is enabled.
        RUNTIME_API void Assign(FHandle& Handle, CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides);

        // For draws rebuilt every frame with nowhere to keep a handle, held until it goes unasked for a while. -1 when Base should draw as is.
        RUNTIME_API int32 AcquireForFrame(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides);

        // Repacks every slot whose base material has changed since, from the main thread before the worlds sync.
        RUNTIME_API void Refresh();

        // Each live slot with the slot of the material it overrides, as of the last Refresh.
        template<typename TFunc>
        void ForEachSlot(TFunc&& Func) const
        {
            FScopeLock Lock(Mutex);
            for (const FEntry& Entry : Entries)
            {
                if (Entry.RefCount != 0u && Entry.Slot >= 0 && Entry.BaseSlot >= 0)
                {
                    Func((uint32)Entry.Slot, (uint32)Entry.BaseSlot);
                }
            }
        }

        RUNTIME_API uint32 GetNumSlots() const;

    private:

        struct FEntry
        {
            TWeakObjectPtr<CMaterialInterface>      Base;
            TVector<SMaterialParameterOverride>     Overrides;
            uint64                                  Key = 0;
            // Which of its textures were resident when packed, zero when it overrides none.
            uint64                                  TextureResidency = 0;
            uint32                                  BaseRevision = 0;
            uint32                                  RefCount = 0;
            uint32                                  LastFrameUse = 0;
            int32                                   Slot = -1;
            int32                                   BaseSlot = -1;
            bool                                    bFrameHeld = false;
        };

        // Long enough that a system flickering in and out of view keeps its slot rather than churning the table.
        static constexpr uint32 kFrameHoldFrames = 120;

        int32 AcquireEntryLocked(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides);
        void  ReleaseEntry(uint32 Index);
        void  ReleaseEntryLocked(uint32 Index);

        // Base's block with every override applied to the parameter of that name, as whatever type Base declares it now.
        static void BuildUniforms(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides, FMaterialUniforms& Out);
        static bool AnyEnabled(TSpan<const SMaterialParameterOverride> Overrides);
        static uint64 TextureResidencyOf(TSpan<const SMaterialParameterOverride> Overrides);

        mutable FMutex              Mutex;
        TVector<FEntry>             Entries;
        TVector<uint32>             FreeEntries;
        THashMap<uint64, uint32>    EntryByKey;
        uint32                      FrameCounter = 0;
    };
}
