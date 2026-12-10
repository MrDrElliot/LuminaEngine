#pragma once

#include <cstddef>

#include "Containers/Vector.h"
#include "Core/Delegates/Delegate.h"
#include "Core/LuminaMacros.h"
#include "Core/Threading/Atomic.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    struct SScriptCallback;

    /** Managed bindings alive process-wide. */
    RUNTIME_API size_t GetLiveManagedBindingCount();

    /** Drops every managed listener on every delegate, releasing the GCHandles behind them. A handler lives
     *  in the script load context, so it cannot outlive a reload; this is what lets that context unload. */
    RUNTIME_API void ClearAllManagedDelegateBindings();

    // Shared by an owner and every listener bound under it, so ending it stops them all without the owner knowing where they live.
    class FBindingToken
    {
    public:

        RUNTIME_API static FBindingToken* Create();

        void AddRef() { Refs.fetch_add(1, Atomic::MemoryOrderRelaxed); }
        RUNTIME_API void Release();

        // Game thread only. A listener under an ended token is retired by the next broadcast or bind instead of called.
        void End() { bEnded = true; }
        NODISCARD bool HasEnded() const { return bEnded; }

    private:

        FBindingToken() = default;

        TAtomic<uint32> Refs{ 1 };
        bool bEnded = false;
    };

    // Non-templated base of every reflectable script delegate; sits at offset 0 of TScriptDelegate<T>.
    class FScriptDelegateBase
    {
    public:

        using FThunk = void(*)(void* Context, const void* Payload);

        // Runs in place of each listener's plain call, so a broadcaster can keep one handler's mess from reaching the next.
        using FListenerGuard = void(*)(FThunk Thunk, void* Context, const void* Payload);

        FScriptDelegateBase() = default;
        RUNTIME_API ~FScriptDelegateBase();

        // Listeners belong to the delegate's identity, so a copy starts unbound and assigning a value keeps them.
        FScriptDelegateBase(const FScriptDelegateBase&) {}
        FScriptDelegateBase& operator=(const FScriptDelegateBase&) { return *this; }
        FScriptDelegateBase& operator=(FScriptDelegateBase&&) noexcept { return *this; }

        // Component storage relocates by move-construct and destroy, so the new address inherits the listeners.
        RUNTIME_API FScriptDelegateBase(FScriptDelegateBase&& Other) noexcept;

        // Unbinds by id wherever the listener now lives, so a binding outlives its delegate being relocated.
        RUNTIME_API static bool UnbindManagedAnywhere(const void* LastKnownAddress, uint64 Id);

        // Registers a managed listener, which the delegate owns and releases when it retires. Game thread only.
        RUNTIME_API uint64 BindManaged(SScriptCallback Callback, FBindingToken* Token = nullptr);

        // The same with the invoke step supplied, which is what lets a test drive a listener with no .NET host.
        RUNTIME_API uint64 BindManaged(FThunk Thunk, void* Context, FBindingToken* Token = nullptr);

        // Removes a managed listener by id. Reentrancy-safe.
        RUNTIME_API bool UnbindManaged(uint64 Id);

        // Drops every managed listener; the managed side owns the GCHandles.
        RUNTIME_API void ClearManaged();

        // Drops every listener, native and managed alike.
        RUNTIME_API void RemoveAll();

        // Fills the id and callback token of each live managed listener, oldest first, and returns how many there are.
        RUNTIME_API int32 GetManagedListeners(uint64* OutIds, uint64* OutTokens, int32 Capacity) const;

        RUNTIME_API bool   HasManagedBindings() const;
        RUNTIME_API size_t GetManagedBindingCount() const;

        // Native and managed together, which the details panel subtracts to show the two separately.
        RUNTIME_API size_t GetBindingCount() const;

        NODISCARD bool IsBound() const { return LiveCount != 0; }

    protected:

        // One listener, native or managed. A native bind owns Context and supplies Destroy; a managed one does not.
        struct FListener
        {
            uint64 Id       = 0;
            FThunk Thunk    = nullptr;
            void*  Context  = nullptr;
            void (*Destroy)(void*) = nullptr;
            FBindingToken* Token = nullptr;
        };

        // Every broadcast open on this delegate, so destroying the owner can flag all of them at once.
        struct FBroadcastFrame
        {
            FBroadcastFrame*     Previous = nullptr;
            FScriptDelegateBase* Relocated = nullptr;
            TVector<FListener>   PendingDestroy;
            bool                 bAlive   = true;
        };

        RUNTIME_API uint64 AddListener(FThunk Thunk, void* Context, void (*Destroy)(void*), FBindingToken* Token = nullptr);
        RUNTIME_API bool   RemoveListener(uint64 Id);

        // Fans out to every listener; Payload points at the blittable arg, or nullptr for no payload.
        RUNTIME_API bool BroadcastAll(const void* Payload, FListenerGuard Guard = nullptr);

        RUNTIME_API static uint64 GenerateId();

    private:

        static bool OwnsResources(const FListener& Listener);
        static void DiscardListener(const FListener& Listener);

        void RetireAt(int32 Index);
        void RetireEnded();
        void Compact();
        void EndOpenBroadcasts();
        FBroadcastFrame* OutermostBroadcast() const;

        TVector<FListener> Listeners;
        FBroadcastFrame*   ActiveBroadcast = nullptr;
        uint16             LiveCount = 0;
        uint16             LockCount = 0;
        bool               bCompactionPending = false;
    };

    /** One broadcast's arguments, laid out as a plain C struct in declaration order. */
    template<typename... TArgs>
    struct TArgPack;

    template<>
    struct TArgPack<> {};

    template<typename A0>
    struct TArgPack<A0>
    {
        A0 V0;
        static constexpr size_t Off0() { return offsetof(TArgPack, V0); }
    };

    template<typename A0, typename A1>
    struct TArgPack<A0, A1>
    {
        A0 V0; A1 V1;
        static constexpr size_t Off0() { return offsetof(TArgPack, V0); }
        static constexpr size_t Off1() { return offsetof(TArgPack, V1); }
    };

    template<typename A0, typename A1, typename A2>
    struct TArgPack<A0, A1, A2>
    {
        A0 V0; A1 V1; A2 V2;
        static constexpr size_t Off0() { return offsetof(TArgPack, V0); }
        static constexpr size_t Off1() { return offsetof(TArgPack, V1); }
        static constexpr size_t Off2() { return offsetof(TArgPack, V2); }
    };

    template<typename A0, typename A1, typename A2, typename A3>
    struct TArgPack<A0, A1, A2, A3>
    {
        A0 V0; A1 V1; A2 V2; A3 V3;
        static constexpr size_t Off0() { return offsetof(TArgPack, V0); }
        static constexpr size_t Off1() { return offsetof(TArgPack, V1); }
        static constexpr size_t Off2() { return offsetof(TArgPack, V2); }
        static constexpr size_t Off3() { return offsetof(TArgPack, V3); }
    };

    template<typename A0, typename A1, typename A2, typename A3, typename A4>
    struct TArgPack<A0, A1, A2, A3, A4>
    {
        A0 V0; A1 V1; A2 V2; A3 V3; A4 V4;
        static constexpr size_t Off0() { return offsetof(TArgPack, V0); }
        static constexpr size_t Off1() { return offsetof(TArgPack, V1); }
        static constexpr size_t Off2() { return offsetof(TArgPack, V2); }
        static constexpr size_t Off3() { return offsetof(TArgPack, V3); }
        static constexpr size_t Off4() { return offsetof(TArgPack, V4); }
    };

    template<typename A0, typename A1, typename A2, typename A3, typename A4, typename A5>
    struct TArgPack<A0, A1, A2, A3, A4, A5>
    {
        A0 V0; A1 V1; A2 V2; A3 V3; A4 V4; A5 V5;
        static constexpr size_t Off0() { return offsetof(TArgPack, V0); }
        static constexpr size_t Off1() { return offsetof(TArgPack, V1); }
        static constexpr size_t Off2() { return offsetof(TArgPack, V2); }
        static constexpr size_t Off3() { return offsetof(TArgPack, V3); }
        static constexpr size_t Off4() { return offsetof(TArgPack, V4); }
        static constexpr size_t Off5() { return offsetof(TArgPack, V5); }
    };

    namespace Delegates
    {
        template<typename TCallable, typename TPack, typename... TArgs>
        struct TPackInvoker;

        template<typename TCallable, typename TPack>
        struct TPackInvoker<TCallable, TPack>
        {
            static void Invoke(TCallable& Callable, const TPack&) { Callable(); }
        };

        template<typename TCallable, typename TPack, typename A0>
        struct TPackInvoker<TCallable, TPack, A0>
        {
            static void Invoke(TCallable& Callable, const TPack& Pack) { Callable(Pack.V0); }
        };

        template<typename TCallable, typename TPack, typename A0, typename A1>
        struct TPackInvoker<TCallable, TPack, A0, A1>
        {
            static void Invoke(TCallable& Callable, const TPack& Pack) { Callable(Pack.V0, Pack.V1); }
        };

        template<typename TCallable, typename TPack, typename A0, typename A1, typename A2>
        struct TPackInvoker<TCallable, TPack, A0, A1, A2>
        {
            static void Invoke(TCallable& Callable, const TPack& Pack) { Callable(Pack.V0, Pack.V1, Pack.V2); }
        };

        template<typename TCallable, typename TPack, typename A0, typename A1, typename A2, typename A3>
        struct TPackInvoker<TCallable, TPack, A0, A1, A2, A3>
        {
            static void Invoke(TCallable& Callable, const TPack& Pack) { Callable(Pack.V0, Pack.V1, Pack.V2, Pack.V3); }
        };

        template<typename TCallable, typename TPack, typename A0, typename A1, typename A2, typename A3, typename A4>
        struct TPackInvoker<TCallable, TPack, A0, A1, A2, A3, A4>
        {
            static void Invoke(TCallable& Callable, const TPack& Pack) { Callable(Pack.V0, Pack.V1, Pack.V2, Pack.V3, Pack.V4); }
        };

        template<typename TCallable, typename TPack, typename A0, typename A1, typename A2, typename A3, typename A4, typename A5>
        struct TPackInvoker<TCallable, TPack, A0, A1, A2, A3, A4, A5>
        {
            static void Invoke(TCallable& Callable, const TPack& Pack) { Callable(Pack.V0, Pack.V1, Pack.V2, Pack.V3, Pack.V4, Pack.V5); }
        };
    }

    // A reflectable multicast event native C++ and C# scripts can bind to, carrying reflected arguments.
    template<typename... TArgs>
    class TScriptDelegate : public FScriptDelegateBase
    {
    public:

        using FPack = TArgPack<TArgs...>;

        static_assert(sizeof...(TArgs) <= 6, "A script delegate carries at most six arguments.");

        TScriptDelegate() = default;

        // Same identity rules as the base, spelled out because a defaulted copy would not be inert.
        ~TScriptDelegate() = default;
        TScriptDelegate(const TScriptDelegate&) {}
        TScriptDelegate(TScriptDelegate&& Other) noexcept : FScriptDelegateBase(std::move(Other)) {}
        TScriptDelegate& operator=(const TScriptDelegate&) { return *this; }
        TScriptDelegate& operator=(TScriptDelegate&&) noexcept { return *this; }

        template<std::invocable<const TArgs&...> TFunc>
        FDelegateHandle AddStatic(TFunc&& Func) { return AddCallable(std::forward<TFunc>(Func)); }

        template<std::invocable<const TArgs&...> TLambda>
        FDelegateHandle AddLambda(TLambda&& Lambda) { return AddCallable(std::forward<TLambda>(Lambda)); }

        // An object with a BindingTokenFor overload, such as a script, drops this binding by itself when its token ends.
        template<typename TObject, typename TMemFunc>
        requires std::is_member_function_pointer_v<TMemFunc> && std::invocable<TMemFunc, TObject*, const TArgs&...>
        FDelegateHandle AddMember(TObject* Object, TMemFunc Method)
        {
            FBindingToken* Token = nullptr;
            if constexpr (requires { BindingTokenFor(Object); })
            {
                Token = BindingTokenFor(Object);
            }
            return AddCallable([Object, Method](const TArgs&... Args) { (Object->*Method)(Args...); }, Token);
        }

        bool Remove(FDelegateHandle Handle) { return RemoveListener(Handle.ID); }

        // False when a listener destroyed or moved this delegate, so the caller must not touch its owner again.
        bool Broadcast(const TArgs&... Args)
        {
            if (!IsBound())
            {
                return true;
            }

            const FPack Pack{ Args... };
            return BroadcastAll(&Pack);
        }

        // Broadcast with every listener's call made through Guard.
        bool BroadcastGuarded(FListenerGuard Guard, const TArgs&... Args)
        {
            if (!IsBound())
            {
                return true;
            }

            const FPack Pack{ Args... };
            return BroadcastAll(&Pack, Guard);
        }

        /** Broadcasts then drops every listener, for a one-shot event such as engine startup. */
        void BroadcastAndClear(const TArgs&... Args)
        {
            if (Broadcast(Args...))
            {
                RemoveAll();
            }
        }

    private:

        template<std::invocable<const TArgs&...> TCallable>
        FDelegateHandle AddCallable(TCallable&& Callable, FBindingToken* Token = nullptr)
        {
            using FOwned = std::decay_t<TCallable>;

            FOwned* Owned = new FOwned(std::forward<TCallable>(Callable));
            const uint64 Id = AddListener(
                [](void* Context, const void* Payload)
                {
                    Delegates::TPackInvoker<FOwned, FPack, TArgs...>::Invoke(
                        *static_cast<FOwned*>(Context), *static_cast<const FPack*>(Payload));
                },
                Owned,
                [](void* Context) { delete static_cast<FOwned*>(Context); },
                Token);

            return FDelegateHandle{ Id };
        }
    };

    using FScriptDelegate = TScriptDelegate<>;

    static_assert(sizeof(TScriptDelegate<int>) == sizeof(FScriptDelegate),
        "TScriptDelegate size must be payload-independent (no payload is stored).");
}
