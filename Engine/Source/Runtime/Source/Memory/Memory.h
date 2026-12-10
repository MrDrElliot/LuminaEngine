#pragma once

#if defined(LE_DEBUG)
#define ENABLE_VALIDATE_ARGS
#endif
#include <rpmalloc.h>
#include "Construct.h"
#include <utility>
#include <new>
#include <limits>
#include <xmmintrin.h>
#include <cstring>

#include "Core/LuminaMacros.h"
#include "Core/Math/Scalar.h"
#include "Core/Templates/NumericLimits.h"
#include "Platform/GenericPlatform.h"
#include "Platform/Platform.h"
#include "tracy/TracyC.h"


constexpr size_t DEFAULT_ALIGNMENT = 16;

namespace Lumina::Memory
{
    struct FMalloc
    {
        FMalloc() noexcept;
        ~FMalloc() = default;
        LE_NO_COPYMOVE(FMalloc);

        void* Malloc(size_t Size, size_t Alignment);
        void* Realloc(void* Memory, size_t NewSize, size_t Alignment);
        void Free(void* Memory);
    };
    
    
    
    inline void Memzero(void* Ptr, size_t Size)
    {
        std::memset(Ptr, 0, Size);
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    void Memzero(T* Ptr)
    {
        std::memset(Ptr, 0, sizeof(T));
    }

    inline void Memset(void* Ptr, int Val, size_t Size)
    {
        std::memset(Ptr, Val, Size);
    }

    NODISCARD inline bool MemEqual(const void* A, const void* B, size_t Size)
    {
        return std::memcmp(A, B, Size) == 0;
    }

    template <typename T>
        requires std::is_trivially_copyable_v<T>
    NODISCARD bool MemEqual(const T* A, const T* B)
    {
        return std::memcmp(A, B, sizeof(T)) == 0;
    }

    // Hint the cache to pull the line containing Ptr into every level.
    FORCEINLINE void Prefetch(const void* Ptr)
    {
        #if defined(_MSC_VER) || defined(__SSE__)
        _mm_prefetch(static_cast<const char*>(Ptr), _MM_HINT_T0);
        #else
        __builtin_prefetch(Ptr);
        #endif
    }

    // Prefetch every cache line of [Ptr, Ptr + Size); Size is typically sizeof(*Ptr).
    FORCEINLINE void Prefetch(const void* Ptr, size_t Size)
    {
        const char* Base = static_cast<const char*>(Ptr);
        for (size_t Offset = 0; Offset < Size; Offset += 64)
        {
            Prefetch(Base + Offset);
        }
    }

    RUNTIME_API void Initialize();
    
    RUNTIME_API void InitializeThreadHeap();

    NODISCARD inline bool IsThreadHeapInitialized()
    {
        return rpmalloc_is_thread_initialized();
    }

    inline void ShutdownThreadHeap()
    {
        rpmalloc_thread_finalize(1);
    }

    // Exported because each module links its own rpmalloc, so an inline body would query the caller's empty instance.
    NODISCARD RUNTIME_API size_t GetCurrentMappedMemory();
    NODISCARD RUNTIME_API size_t GetPeakMappedMemory();
    NODISCARD RUNTIME_API size_t GetCachedMemory();
    NODISCARD RUNTIME_API size_t GetCurrentHugeAllocMemory();
    NODISCARD RUNTIME_API size_t GetPeakHugeAllocMemory();
    NODISCARD RUNTIME_API size_t GetTotalMappedMemory();
    NODISCARD RUNTIME_API size_t GetTotalUnmappedMemory();

    // Exact bytes the OS has committed to the allocator, unlike the mapped figure which keeps decommitted holes.
    NODISCARD RUNTIME_API size_t GetCommittedMemory();
    NODISCARD RUNTIME_API bool UsesHugePages();

    // Address space with nothing behind it until VirtualCommit backs a page-aligned range, which then reads as zeros.
    NODISCARD RUNTIME_API void* VirtualReserve(size_t Bytes);
    NODISCARD RUNTIME_API bool VirtualCommit(void* Address, size_t Bytes);
    RUNTIME_API void VirtualRelease(void* Address, size_t Bytes);
    NODISCARD RUNTIME_API size_t GetVirtualPageSize();

    // Writes the allocator's per-thread, per-size-class statistics as text, for diffing two points in a session.
    RUNTIME_API bool DumpAllocatorStatistics(const char* Path);

    // Asks every job worker to hand its cached spans back to the OS at its next idle, which is worth doing after a level unload.
    RUNTIME_API void RequestCacheTrim();

    // A worker about to sleep releases its own cache and the shared span cache here when asked to or when bForce is set.
    RUNTIME_API void TrimThreadCacheIfRequested(bool bForce);

    // Spans this thread's span caches hold, counting a large span by its size in spans.
    NODISCARD RUNTIME_API size_t GetThreadCachedSpans();

    // Unmaps up to MaxSpans of this thread's cached spans and returns how many it unmapped.
    RUNTIME_API size_t TrimThreadCache(size_t MaxSpans);
    
    NODISCARD RUNTIME_API LUMINA_ALLOCATION LUMINA_RESTRICT_RETURN void* Malloc(size_t Size, size_t Alignment = DEFAULT_ALIGNMENT) LUMINA_ALLOC_SIZE(1);

    inline void* MallocOrThrow(size_t Size, size_t Alignment = DEFAULT_ALIGNMENT)
    {
        if (void* Allocation = Malloc(Size == 0 ? 1 : Size, Alignment))
        {
            return Allocation;
        }
        throw std::bad_alloc();
    }


    // No restrict here, since a reallocation is allowed to hand back the pointer it was given.
    NODISCARD RUNTIME_API LUMINA_ALLOCATION void* Realloc(void* Memory, size_t NewSize, size_t OriginalAlignment = DEFAULT_ALIGNMENT) LUMINA_ALLOC_SIZE(2);

    // Bytes the allocator actually reserved, which is the requested size rounded up to a size class.
    NODISCARD RUNTIME_API size_t GetAllocationSize(void* Memory);

    // Claims the slack GetAllocationSize reports, so a growing buffer can skip the copy when it fits.
    NODISCARD RUNTIME_API bool TryExpandInPlace(void* Memory, size_t NewSize);

    RUNTIME_API void Free(void*& Memory);

    // Skips the per-allocation tracking ledger, for an owner that counts its own allocations as a category.
    NODISCARD RUNTIME_API LUMINA_ALLOCATION LUMINA_RESTRICT_RETURN void* MallocUntracked(size_t Size, size_t Alignment = DEFAULT_ALIGNMENT) LUMINA_ALLOC_SIZE(1);
    RUNTIME_API void FreeUntracked(void* Memory);

    // The calling thread's scratch arena, reachable without Allocator.h, which the containers cannot include.
    NODISCARD RUNTIME_API LUMINA_ALLOCATION LUMINA_RESTRICT_RETURN void* ScratchAllocate(size_t Size, size_t Alignment) LUMINA_ALLOC_SIZE(1);

    // The calling thread's frame arena, reset once per frame rather than per FMemMark scope.
    NODISCARD RUNTIME_API void* FrameAllocate(size_t Size, size_t Alignment);

    template<typename T, typename ... ConstructorParams>
    requires std::is_constructible_v<T, ConstructorParams...> && (!std::is_array_v<T>)
    NODISCARD FORCEINLINE T* New(ConstructorParams&&... Params)  // NOLINT(cppcoreguidelines-missing-std-forward)
    {
        void* Memory = Malloc(sizeof(T), alignof(T));
        return ConstructAt(static_cast<T*>(Memory), std::forward<ConstructorParams>(Params)...);
    }

    
    namespace Private
    {
        template<typename T, std::invocable<T*> TConstructor>
            requires (std::is_object_v<T> && !std::is_array_v<T>)
        T* ConstructArray(size_t NumElements, TConstructor&& Constructor)
        {
            constexpr size_t Alignment = Math::Max(alignof(T), size_t(16));
            constexpr size_t HeaderSize = Math::Max(Alignment, sizeof(size_t));
            if (NumElements > (TNumericLimits<size_t>::Max() - HeaderSize) / sizeof(T))
            {
                throw std::bad_array_new_length();
            }
            void* Allocation = MallocOrThrow(HeaderSize + sizeof(T) * NumElements, Alignment);
            auto* Elements = reinterpret_cast<T*>(static_cast<uint8*>(Allocation) + HeaderSize);
            std::memcpy(reinterpret_cast<uint8*>(Elements) - sizeof(size_t), &NumElements, sizeof(size_t));
            size_t Constructed = 0;
            try
            {
                for (; Constructed < NumElements; ++Constructed)
                {
                    Constructor(Elements + Constructed);
                }
            }
            catch (...)
            {
                while (Constructed != 0)
                {
                    DestroyAt(Elements + --Constructed);
                }
                Free(Allocation);
                throw;
            }
            return Elements;
        }
    }

    template<typename T, typename ... TArgs>
        requires requires (void* Storage, TArgs&&... Args) { ::new (Storage) T(static_cast<TArgs&&>(Args)...); }
    NODISCARD FORCEINLINE T* NewArray(const size_t NumElements, TArgs&&... Args)
    {
        return Private::ConstructArray<T>(NumElements, [&](T* Element)
        {
            ConstructAt(Element, std::forward<TArgs>(Args)...);
        });
    }

    template<std::copy_constructible T>
    NODISCARD FORCEINLINE T* NewArray(const size_t NumElements, const T& Value)
    {
        return Private::ConstructArray<T>(NumElements, [&](T* Element)
        {
            ConstructAt(Element, Value);
        });
    }

    template<typename T>
        requires std::is_destructible_v<T>
    FORCEINLINE void DeleteArray(T* Array)
    {
        if (Array == nullptr)
        {
            return;
        }
        constexpr size_t Alignment = Math::Max(alignof(T), size_t(16));
        constexpr size_t HeaderSize = Math::Max(Alignment, sizeof(size_t));
        size_t NumElements;
        std::memcpy(&NumElements, reinterpret_cast<uint8*>(Array) - sizeof(size_t), sizeof(size_t));
        while (NumElements != 0)
        {
            DestroyAt(Array + --NumElements);
        }
        void* Allocation = reinterpret_cast<uint8*>(Array) - HeaderSize;
        Free(Allocation);
    }

    template<typename T>
        requires std::is_destructible_v<T>
    void Delete(T* Type)
    {
        if (Type == nullptr)
        {
            return;
        }
        DestroyAt(Type);
        void* Allocation = const_cast<void*>(static_cast<const void*>(Type));
        Free(Allocation);
    }

    template<typename T>
        requires std::is_object_v<T>
    void Free(T*& Type)
    {
        void* Allocation = const_cast<void*>(static_cast<const void*>(Type));
        Free(Allocation);
        Type = nullptr;
    }

}

#if defined(LE_PLATFORM_WINDOWS) || defined(REFLECTION_PARSER)
    #define LUMINA_THIRDPARTY_ALLOC_API
#else
    #define LUMINA_THIRDPARTY_ALLOC_API DLL_EXPORT
#endif

extern "C"
{
    LUMINA_THIRDPARTY_ALLOC_API void* LmThirdPartyMalloc(size_t Size, const char* Category);
    LUMINA_THIRDPARTY_ALLOC_API void* LmThirdPartyRealloc(void* Ptr, size_t Size, const char* Category);
    LUMINA_THIRDPARTY_ALLOC_API void* LmThirdPartyCalloc(size_t Count, size_t Size, const char* Category);
    LUMINA_THIRDPARTY_ALLOC_API void  LmThirdPartyFree(void* Ptr);
}


#define DECLARE_MODULE_ALLOCATOR_OVERRIDES() \
    void* operator new(std::size_t size) { return Lumina::Memory::MallocOrThrow(size); } \
    void operator delete(void* ptr) noexcept { Lumina::Memory::Free(ptr); } \
    void* operator new[](std::size_t size) { return Lumina::Memory::MallocOrThrow(size); } \
    void operator delete[](void* ptr) noexcept { Lumina::Memory::Free(ptr); } \
    void* operator new(std::size_t size, std::align_val_t align) { return Lumina::Memory::MallocOrThrow(size, static_cast<size_t>(align)); } \
    void* operator new[](std::size_t size, std::align_val_t align) { return Lumina::Memory::MallocOrThrow(size, static_cast<size_t>(align)); } \
    void operator delete(void* ptr, std::align_val_t) noexcept { Lumina::Memory::Free(ptr); } \
    void operator delete[](void* ptr, std::align_val_t) noexcept { Lumina::Memory::Free(ptr); } \
    void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return Lumina::Memory::Malloc(size); } \
    void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return Lumina::Memory::Malloc(size); } \
    void operator delete(void* ptr, const std::nothrow_t&) noexcept { Lumina::Memory::Free(ptr); } \
    void operator delete[](void* ptr, const std::nothrow_t&) noexcept { Lumina::Memory::Free(ptr); } \
    void operator delete(void* ptr, std::size_t) noexcept { Lumina::Memory::Free(ptr); } \
    void operator delete[](void* ptr, std::size_t) noexcept { Lumina::Memory::Free(ptr); } \
    void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { Lumina::Memory::Free(ptr); } \
    void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { Lumina::Memory::Free(ptr); } \


