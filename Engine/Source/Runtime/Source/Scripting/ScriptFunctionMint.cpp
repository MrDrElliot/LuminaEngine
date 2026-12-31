#include "RuntimePCH.h"
#include "ScriptFunctionMint.h"

#include "Core/Object/ScriptClass.h"
#include "Core/Reflection/ReflectionDesc.h"
#include "Log/Log.h"
#include "ScriptStruct.h"
#include "ScriptableObject.h"
#include "DotNet/DotNetHost.h"
#include "Core/Object/Object.h"
#include "ManagedTypeRegistry.h"

namespace Lumina::Scripting
{
    FFunction* MintScriptFunction(CStruct& Owner, CScriptStruct& LayoutRecord, const FName& Name,
                                  const FScriptExportSchema& ParamSchema, int32 ReturnIndex,
                                  FFunction::FNativeFuncPtr Thunk, EFunctionFlags ExtraFlags,
                                  const FScriptExportMeta& Meta)
    {
        TVector<FProperty*> Params;
        Params.Reserve(ParamSchema.Fields.Num());

        const CScriptStruct::FEmittedLayout Layout = LayoutRecord.EmitLayoutInto(&Owner, 0, ParamSchema, &Params);

        // A field the emitter could not describe is dropped, which would shift every parameter after it.
        if (Params.Num() != ParamSchema.Fields.Num())
        {
            LOG_ERROR("Script function '{}' on '{}': {} of {} parameters could be described, so it is not minted",
                Name, Owner.GetName(), Params.Num(), ParamSchema.Fields.Num());
            return nullptr;
        }

        if (Layout.EndOffset > UINT16_MAX)
        {
            LOG_ERROR("Script function '{}' on '{}': a {}-byte frame is past what a parameter offset can address",
                Name, Owner.GetName(), Layout.EndOffset);
            return nullptr;
        }

        // Viewing the schema's strings is enough, since the builder copies them into the owner's arena.
        TVector<FString> Keys;
        TVector<FMetadataEntry> Metadata;
        Keys.Reserve(Meta.Entries.Num());
        Metadata.Reserve(Meta.Entries.Num());
        for (const FScriptExportMetaArg& Entry : Meta.Entries)
        {
            Keys.Add(Entry.Key.ToString());
            Metadata.Emplace(*Keys.Last(), *Entry.Value);
        }

        FFunction* Function = FFunctionBuilder::BuildMinted(Owner.GetPropertyArena(), &Owner, Name,
            EFunctionFlags::ScriptCallable | ExtraFlags, Params, ReturnIndex, (uint16)Layout.EndOffset, Thunk,
            TSpan<const FMetadataEntry>(Metadata.GetData(), Metadata.Num()));

        if (Function == nullptr)
        {
            return nullptr;
        }

        Owner.AddFunction(Function);

        return Function;
    }

    void MintScriptFunctions(CStruct& Owner, CScriptStruct& LayoutRecord, TSpan<const FScriptExportFunction> Declared, FFunction::FNativeFuncPtr Thunk)
    {
        for (const FScriptExportFunction& Entry : Declared)
        {
            FScriptExportSchema ParamSchema;
            ParamSchema.Fields = Entry.Params;
            MintScriptFunction(Owner, LayoutRecord, Entry.Name, ParamSchema, Entry.ReturnIndex, Thunk, static_cast<EFunctionFlags>(Entry.Flags), Entry.Meta);
        }
    }
}

namespace Lumina::Scripting
{
    namespace
    {
        // Into the generated entry point once one is published, skipping the dispatcher entirely.
        bool InvokeDirectly(const FFunction& Function, void* Target, void* Frame)
        {
            using FDirect = void (*)(void*, void*, const int32*);
            const auto Invoker = reinterpret_cast<FDirect>(Function.GetManagedInvoker());
            if (Invoker != nullptr)
            {
                Invoker(Target, Frame, Function.GetManagedOffsets());
            }
            return Invoker != nullptr;
        }
    }

    FFunction* MintScriptOverride(CScriptClass& Class, const FFunction& Base, FFunction::FNativeFuncPtr Thunk)
    {
        FFunction* Override = FFunctionBuilder::BuildMinted(Class.GetPropertyArena(), &Class,
            Base.GetFunctionName(),
            Base.GetFunctionFlags() | EFunctionFlags::ScriptImplemented | EFunctionFlags::ScriptCallable,
            Base.GetParams(), Base.HasReturn() ? Base.GetParams().Num() - 1 : -1,
            Base.GetParmsSize(), Thunk);

        if (Override == nullptr)
        {
            return nullptr;
        }

        Class.AddFunction(Override);
        Class.ScriptOverrideFunctions.Add(Base.GetFunctionName(), Override);
        return Override;
    }

    void ScriptFunctionThunk(const FFunction& Function, void* Context, void* Frame)
    {
        CObject* Object = static_cast<CObject*>(Context);
        if (Object == nullptr)
        {
            LOG_ERROR("Script function '{}' was invoked with no object to call it on", Function.GetFunctionName());
            return;
        }

        void* Instance = Scriptable::GetOrCreateInstance(Object);
        if (Instance == nullptr)
        {
            LOG_ERROR("Script function '{}': '{}' has no managed instance to call it on",
                Function.GetFunctionName(), Object->GetName());
            return;
        }

        if (InvokeDirectly(Function, Instance, Frame))
        {
            return;
        }

        static DotNet::TManagedExport<void (*)(void*, const void*, void*)> Dispatcher("InvokeScriptFunction");
        auto* Dispatch = Dispatcher.Get();
        if (Dispatch == nullptr)
        {
            LOG_ERROR("Script function '{}' cannot run: the managed dispatcher is not available",
                Function.GetFunctionName());
            return;
        }

        Dispatch(Instance, &Function, Frame);
    }

    void ScriptStructFunctionThunk(const FFunction& Function, void* Context, void* Frame)
    {
        if (Context == nullptr || InvokeDirectly(Function, Context, Frame))
        {
            return;
        }
        static DotNet::TManagedExport<void (*)(void*, const char*, const void*, void*)> Dispatcher("InvokeScriptStructFunction");
        if (auto* Dispatch = Dispatcher.Get())
        {
            Dispatch(Context, *Function.GetOwnerStruct()->GetName(), &Function, Frame);
        }
    }

    void PublishManagedInvoker(const FFunction& Function, void* Invoker, const int32* Offsets)
    {
        TVector<const FFunction*>& PublishedInvokers = FManagedTypeRegistry::Get().GetPublishedInvokers();
        if (Function.GetManagedInvoker() == nullptr)
        {
            PublishedInvokers.Add(&Function);
        }
        Function.SetManagedInvoker(Invoker, Offsets);
    }

    void ClearManagedInvokers()
    {
        TVector<const FFunction*>& PublishedInvokers = FManagedTypeRegistry::Get().GetPublishedInvokers();
        for (const FFunction* Function : PublishedInvokers)
        {
            Function->SetManagedInvoker(nullptr, nullptr);
        }
        PublishedInvokers.Reset();
    }
}
