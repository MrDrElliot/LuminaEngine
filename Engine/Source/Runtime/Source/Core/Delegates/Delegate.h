#pragma once

#include "Containers/Vector.h"
#include "Containers/Function.h"
#include "Core/Assertions/Assert.h"
#include "Core/Threading/Atomic.h"
#include "ModuleAPI.h"

namespace Lumina
{
    // One counter per process, since a static inside the template would give each module its own and their handles would collide.
    RUNTIME_API uint64 NewDelegateHandleID();

    // Handle for tracking delegates
    struct FDelegateHandle
    {
        uint64 ID = 0;
        
        bool IsValid() const { return ID != 0; }
        void Reset() { ID = 0; }
        
        bool operator==(const FDelegateHandle& Other) const { return ID == Other.ID; }
        bool operator!=(const FDelegateHandle& Other) const { return ID != Other.ID; }
    };

    template<typename R, typename ... TArgs>
    class TBaseDelegate
    {
    public:
        using FFunc = TFunction<R(TArgs...)>;

        TBaseDelegate() = default;
        
        template<typename TFunc>
        requires(std::is_invocable_r_v<R, TFunc, TArgs...>)
        static TBaseDelegate CreateStatic(TFunc&& Func)
        {
            TBaseDelegate Delegate;
            Delegate.Func = std::forward<TFunc>(Func);
            return Delegate;
        }

        template<typename TObject, typename TMemFunc>
        requires std::is_member_function_pointer_v<TMemFunc> && std::is_invocable_r_v<R, TMemFunc, TObject*, TArgs...>
        static TBaseDelegate CreateMember(TObject* Object, TMemFunc Method)
        {
            TBaseDelegate Delegate;
            Delegate.Func = [Object, Method](TArgs... args) -> R
            {
                return (Object->*Method)(std::forward<TArgs>(args)...);
            };
            return Delegate;
        }

        template<typename TLambda>
        requires(std::is_invocable_r_v<R, TLambda, TArgs...>)
        static TBaseDelegate CreateLambda(TLambda&& Lambda)
        {
            TBaseDelegate Delegate;
            Delegate.Func = std::forward<TLambda>(Lambda);
            return Delegate;
        }

        bool IsBound() const { return static_cast<bool>(Func); }

        template<typename... TCallArgs>
        requires std::invocable<const FFunc&, TCallArgs...>
        R Execute(TCallArgs&&... Args) const
        {
            ASSERT(Func);

            if constexpr (std::is_void_v<R>)
            {
                Func(std::forward<TCallArgs>(Args)...);
                return;
            }
            else
            {
                return Func(std::forward<TCallArgs>(Args)...);
            }
        }

        // Calls the bound function if any. Only valid for void-returning delegates.
        template<typename... TCallArgs>
        bool ExecuteIfBound(TCallArgs&&... Args) const requires(std::is_void_v<R> && std::invocable<const FFunc&, TCallArgs...>)
        {
            if (!Func)
            {
                return false;
            }
            Func(std::forward<TCallArgs>(Args)...);
            return true;
        }

        void Unbind() { Func = nullptr; }

    private:
        FFunc Func;
    };
    
    template<typename R, typename... Args>
    class TMulticastDelegate
    {
    public:
        using FBase = TBaseDelegate<R, Args...>;

        TMulticastDelegate() noexcept = default;

        // Flags every open broadcast so it stops iterating and leaves this object alone on the way out.
        ~TMulticastDelegate()
        {
            for (FBroadcastFrame* Frame = ActiveBroadcast; Frame != nullptr; Frame = Frame->Previous)
            {
                Frame->bAlive = false;
            }
        }
        TMulticastDelegate(const TMulticastDelegate&) = delete;
        TMulticastDelegate& operator=(const TMulticastDelegate&) = delete;
        TMulticastDelegate(TMulticastDelegate&&) = delete;
        TMulticastDelegate& operator=(TMulticastDelegate&&) = delete;

        template<typename TFunc>
        requires std::is_invocable_r_v<R, TFunc, Args...>
        NODISCARD FDelegateHandle AddStatic(TFunc&& Func)
        {
            return Add(FBase::CreateStatic(std::forward<TFunc>(Func)));
        }

        template<typename TObject, typename TMemFunc>
        requires std::is_member_function_pointer_v<TMemFunc> && std::is_invocable_r_v<R, TMemFunc, TObject*, Args...>
        NODISCARD FDelegateHandle AddMember(TObject* Object, TMemFunc Method)
        {
            return Add(FBase::CreateMember(Object, Method));
        }

        template<typename TLambda>
        requires std::is_invocable_r_v<R, TLambda, Args...>
        NODISCARD FDelegateHandle AddLambda(TLambda&& Lambda)
        {
            return Add(FBase::CreateLambda(std::forward<TLambda>(Lambda)));
        }

        bool Remove(FDelegateHandle Handle)
        {
            if (!Handle.IsValid())
            {
                return false;
            }

            for (int32 Index = 0; Index < InvocationList.Num(); ++Index)
            {
                if (InvocationList[Index].Handle == Handle)
                {
                    if (LockCount > 0)
                    {
                        DeferRemove(InvocationList[Index]);
                    }
                    else
                    {
                        InvocationList.RemoveAt(Index);
                    }
                    return true;
                }
            }
            return false;
        }

        void RemoveAll()
        {
            Clear();
        }

        void Clear()
        {
            if (LockCount > 0)
            {
                for (FDelegateEntry& Entry : InvocationList)
                {
                    DeferRemove(Entry);
                }
            }
            else
            {
                InvocationList.Reset();
                InvocationList.Shrink();
            }
        }

        // False when a listener destroyed this delegate, so the caller must not touch its owner again.
        template<typename... CallArgs>
        requires std::invocable<const typename FBase::FFunc&, CallArgs&...>
        bool Broadcast(CallArgs&&... args)
        {
            // A handler is free to destroy whatever owns this delegate, so nothing below touches a dead this.
            FBroadcastFrame Frame;
            Frame.Previous  = ActiveBroadcast;
            ActiveBroadcast = &Frame;

            ++LockCount;

            const int32 Count = InvocationList.Num();
            for (int32 Index = 0; Index < Count && Frame.bAlive; ++Index)
            {
                if (InvocationList[Index].Delegate.IsBound())
                {
                    FBase Delegate = InvocationList[Index].Delegate;
                    Delegate.Execute(args...);
                }
            }

            if (!Frame.bAlive)
            {
                return false;
            }

            ActiveBroadcast = Frame.Previous;
            Unlock();
            return true;
        }

        template<typename... CallArgs>
        requires std::invocable<const typename FBase::FFunc&, CallArgs&...>
        void BroadcastAndClear(CallArgs&&... args)
        {
            if (Broadcast(std::forward<CallArgs>(args)...))
            {
                Clear();
            }
        }

        bool IsBound() const
        {
            for (const FDelegateEntry& Entry : InvocationList)
            {
                if (Entry.Delegate.IsBound())
                {
                    return true;
                }
            }
            return false;
        }

        int32 GetCount() const { return InvocationList.Num(); }

    private:
        struct FDelegateEntry
        {
            FDelegateHandle Handle;
            FBase Delegate;
        };

        FDelegateHandle Add(FBase&& Delegate)
        {
            const FDelegateHandle Handle = GenerateHandle();
            InvocationList.Emplace(Handle, std::move(Delegate));
            return Handle;
        }

        // Marks an entry dead during an active broadcast; compacted away on unwind.
        void DeferRemove(FDelegateEntry& Entry)
        {
            Entry.Handle.Reset();
            Entry.Delegate.Unbind();
            bCompactionPending = true;
        }

        void Unlock()
        {
            ASSERT(LockCount > 0);
            if (--LockCount == 0 && bCompactionPending)
            {
                bCompactionPending = false;

                int32 Write = 0;
                for (int32 Read = 0; Read < InvocationList.Num(); ++Read)
                {
                    if (InvocationList[Read].Delegate.IsBound())
                    {
                        if (Write != Read)
                        {
                            InvocationList[Write] = std::move(InvocationList[Read]);
                        }
                        ++Write;
                    }
                }
                InvocationList.SetNum(Write);
            }
        }

        static FDelegateHandle GenerateHandle()
        {
            FDelegateHandle Handle;
            Handle.ID = NewDelegateHandleID();
            return Handle;
        }

        // Every broadcast open on this delegate, so destroying the owner can flag all of them at once.
        struct FBroadcastFrame
        {
            FBroadcastFrame* Previous = nullptr;
            bool             bAlive   = true;
        };

        TVector<FDelegateEntry> InvocationList;
        FBroadcastFrame*        ActiveBroadcast = nullptr;
        int32                   LockCount = 0;
        bool                    bCompactionPending = false;
    };
}

#define DECLARE_MULTICAST_DELEGATE(DelegateName, ...) \
struct DelegateName \
: public Lumina::TMulticastDelegate<void __VA_OPT__(,) __VA_ARGS__> {}

#define DECLARE_MULTICAST_DELEGATE_R(DelegateName, ...) \
struct DelegateName : public Lumina::TMulticastDelegate<__VA_ARGS__> {}
