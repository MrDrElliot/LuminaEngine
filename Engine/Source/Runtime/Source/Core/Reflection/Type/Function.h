#pragma once

#include "Containers/Name.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Core/LuminaMacros.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    class CStruct;
    class FFunctionNamespace;
    class FProperty;
    class FPropertyArena;
    struct FMetadataEntry;
}

namespace Lumina
{
    enum class EFunctionFlags : uint16
    {
        None            = 0,

        // no implicit object argument, so Invoke takes a null context
        Static          = BIT(0),

        // declared const, which is what lets a const object be the context
        Const           = BIT(1),

        // has a vtable slot, so a derived type can replace the body the thunk reaches
        Virtual         = BIT(2),

        // a script subclass of the owning type may override it
        Scriptable      = BIT(3),

        // callable from script rather than only from native
        ScriptCallable  = BIT(4),

        // returns something, which sits after the arguments as the last parameter
        HasReturn       = BIT(5),

        // the body lives in script rather than in C++, so calling it dispatches into managed code
        ScriptImplemented = BIT(6),

        // FUNCTION(Rpc = ...), where the call runs, the C++ spelling of LuminaSharp's Rpc attributes
        RpcBroadcast    = BIT(7),
        RpcHost         = BIT(8),
        RpcOwner        = BIT(9),

        // FUNCTION(NetFlags = ...), mirroring ENetFlags
        NetUnreliable   = BIT(10),
        NetAnyCaller    = BIT(11),

        // FUNCTION(Bind), a command a UI document calls, or a computed value when it takes nothing and returns one
        UIBind          = BIT(12),

        // declared at namespace scope, so it belongs to an FFunctionNamespace rather than a type
        Namespaced      = BIT(13),

        // where a call runs, and what both peers must read alike about it
        RpcMask         = RpcBroadcast | RpcHost | RpcOwner,
        NetMask         = RpcMask | NetUnreliable | NetAnyCaller,
    };

    ENUM_CLASS_FLAGS(EFunctionFlags);

    class FFunction
    {
    public:

        /**
         * Calls the real function, unpacking Frame into typed arguments.
         *
         * Takes the function it is dispatching, which a generated thunk ignores because it only ever serves
         * one, and a shared thunk needs because it serves every script-declared function there is.
         */
        using FNativeFuncPtr = void (*)(const FFunction& Function, void* Context, void* Frame);

        /** The alignment every frame is given, so a frame never has to carry its own. */
        static constexpr size_t kFrameAlignment = alignof(std::max_align_t);

        NODISCARD const FName& GetFunctionName() const { return Name; }

        // Null for a namespace function, which has no type.
        NODISCARD CStruct* GetOwnerStruct() const { return IsNamespaced() ? nullptr : OwnerStruct; }

        // Null for a member, which belongs to a type instead.
        NODISCARD const FFunctionNamespace* GetOwnerNamespace() const { return IsNamespaced() ? OwnerNamespace : nullptr; }

        /** Parameters in declaration order, the return value last when there is one. */
        NODISCARD TSpan<FProperty* const> GetParams() const { return TSpan<FProperty* const>(Params, NumParams); }

        /** Arguments only, so a caller can walk what it has to fill. */
        NODISCARD TSpan<FProperty* const> GetArguments() const
        {
            return TSpan<FProperty* const>(Params, HasReturn() ? NumParams - 1u : NumParams);
        }

        // The last parameter, since a return is always laid out after the arguments.
        NODISCARD FProperty* GetReturnParam() const { return HasReturn() ? Params[NumParams - 1] : nullptr; }

        NODISCARD uint16 GetParmsSize() const { return ParmsSize; }

        NODISCARD EFunctionFlags GetFunctionFlags() const { return Flags; }

        NODISCARD bool IsStatic() const         { return EnumHasAnyFlags(Flags, EFunctionFlags::Static); }
        NODISCARD bool IsConst() const          { return EnumHasAnyFlags(Flags, EFunctionFlags::Const); }
        NODISCARD bool IsVirtual() const        { return EnumHasAnyFlags(Flags, EFunctionFlags::Virtual); }
        NODISCARD bool IsScriptCallable() const { return EnumHasAnyFlags(Flags, EFunctionFlags::ScriptCallable); }
        NODISCARD bool HasReturn() const        { return EnumHasAnyFlags(Flags, EFunctionFlags::HasReturn); }
        NODISCARD bool IsScriptImplemented() const { return EnumHasAnyFlags(Flags, EFunctionFlags::ScriptImplemented); }
        NODISCARD bool IsNamespaced() const     { return EnumHasAnyFlags(Flags, EFunctionFlags::Namespaced); }
        NODISCARD bool IsRpc() const            { return EnumHasAnyFlags(Flags, EFunctionFlags::RpcMask); }

        /** Brings a caller-owned frame of GetParmsSize() bytes up to a valid, default set of arguments. */
        RUNTIME_API void InitializeFrame(void* Frame) const;

        /** Tears the frame back down. Every path out of a call has to reach this, or a string param leaks. */
        RUNTIME_API void DestructFrame(void* Frame) const;

        /** Frame must have been initialized and filled. Context is the object, or null for a static. */
        RUNTIME_API void Invoke(void* Context, void* Frame) const;

        /** The generated managed entry point for a script function, or null while none has been published. */
        NODISCARD void* GetManagedInvoker() const { return ManagedInvoker; }

        NODISCARD const int32* GetManagedOffsets() const { return ManagedOffsets; }

        // A handful of entries, so a scan beats hashing; keys compare case-insensitively like a property's.
        RUNTIME_API const FMetadataEntry* FindMetadata(FStringView Key) const;

        // Empty when the key is absent.
        RUNTIME_API FCStringView GetMetadata(FStringView Key) const;

        NODISCARD bool HasMetadata(FStringView Key) const { return FindMetadata(Key) != nullptr; }

        /** Published by the managed binder on first dispatch, and cleared by it before a generation unloads. */
        void SetManagedInvoker(void* Invoker, const int32* Offsets) const
        {
            ManagedInvoker = Invoker;
            ManagedOffsets = Offsets;
        }

    private:

        friend class FFunctionBuilder;
        friend class FFunctionNamespace;

        FName             Name;

        // Shared, since a function has one owner of either kind and the Namespaced flag says which.
        union
        {
            CStruct*                  OwnerStruct = nullptr;
            const FFunctionNamespace* OwnerNamespace;
        };
        FProperty* const* Params      = nullptr;
        const FMetadataEntry* Metadata = nullptr;
        FNativeFuncPtr    Thunk       = nullptr;
        EFunctionFlags    Flags       = EFunctionFlags::None;
        uint16            NumParams   = 0;
        uint16            ParmsSize   = 0;
        uint16            NumMetadata = 0;

        // Mutable because dispatch holds the function by const reference and publishing is only a cache fill.
        mutable void*         ManagedInvoker = nullptr;
        mutable const int32*  ManagedOffsets = nullptr;
    };

    struct FFunctionDesc;

    /** Assembles an FFunction in a struct's property arena. The one writer of FFunction's members. */
    class FFunctionBuilder
    {
    public:

        /** Null when the declaration is inconsistent, which is reported rather than half-built. */
        RUNTIME_API static FFunction* Build(FPropertyArena& Arena, CStruct* Owner, const FFunctionDesc& Desc,
                                            TSpan<FProperty* const> OrderedParams);

        /**
         * The same thing for a function a script declared, whose name is already interned and whose frame was
         * laid out at runtime rather than by a compiler. Every generated function comes through Build.
         */
        RUNTIME_API static FFunction* BuildMinted(FPropertyArena& Arena, CStruct* Owner, const FName& Name,
                                                  EFunctionFlags Flags, TSpan<FProperty* const> OrderedParams,
                                                  int32 ReturnIndex, uint16 ParmsSize,
                                                  FFunction::FNativeFuncPtr Thunk,
                                                  TSpan<const FMetadataEntry> Metadata = {});

    private:

        // Both entry points land here, so a minted function is held to the same invariants as a generated one.
        static FFunction* BuildCore(FPropertyArena& Arena, CStruct* Owner, const FName& Name, EFunctionFlags Flags,
                                    TSpan<FProperty* const> OrderedParams, int32 ReturnIndex, uint16 ParmsSize,
                                    FFunction::FNativeFuncPtr Thunk, TSpan<const FMetadataEntry> Metadata);
    };

    /**
     * A frame for one call, constructed and destructed with the parameters in it.
     *
     * Small frames stay on the stack, which is every reflected signature in practice; a larger one falls back
     * to the heap rather than capping what can be called.
     */
    class FFunctionFrame
    {
    public:

        RUNTIME_API explicit FFunctionFrame(const FFunction& InFunction);
        RUNTIME_API ~FFunctionFrame();

        LE_NO_COPYMOVE(FFunctionFrame);

        NODISCARD void* GetMemory() const { return Memory; }

        /** Typed access to one argument, by its index in GetParams(). UB if T is not the parameter's type. */
        template<typename T>
        requires std::is_object_v<T>
        T& At(int32 Index) const
        {
            return *reinterpret_cast<T*>(static_cast<uint8*>(Memory) + OffsetOf(Index));
        }

        /** The return slot, which is only valid after Invoke. UB if T is not the return type. */
        template<typename T>
        requires std::is_object_v<T>
        T& Return() const
        {
            return *reinterpret_cast<T*>(static_cast<uint8*>(Memory) + ReturnOffset());
        }

        RUNTIME_API void Invoke(void* Context) const;

    private:

        RUNTIME_API size_t OffsetOf(int32 Index) const;
        RUNTIME_API size_t ReturnOffset() const;

        static constexpr size_t kInlineBytes = 128;

        const FFunction* Function;
        void*            Memory = nullptr;
        alignas(FFunction::kFrameAlignment) uint8 Inline[kInlineBytes];
    };
}
