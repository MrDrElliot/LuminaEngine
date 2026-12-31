#pragma once

#include "Containers/Name.h"
#include "Core/Reflection/Type/Function.h"
#include "Scripting/ScriptExports.h"
#include "ScriptExports.h"

namespace Lumina
{
    class CScriptClass;
    class CScriptStruct;
    class CStruct;
}

namespace Lumina::Scripting
{
    // Mints a function a script type declared onto Owner, laid out by the struct emitter. LayoutRecord owns its element descriptions, and the caller links.
    RUNTIME_API FFunction* MintScriptFunction(CStruct& Owner, CScriptStruct& LayoutRecord, const FName& Name,
                                             const FScriptExportSchema& ParamSchema, int32 ReturnIndex,
                                             FFunction::FNativeFuncPtr Thunk, EFunctionFlags ExtraFlags = EFunctionFlags::None,
                                             const FScriptExportMeta& Meta = {});

    // Mints everything a script type declared. Before the caller links, which flattens functions.
    RUNTIME_API void MintScriptFunctions(CStruct& Owner, CScriptStruct& LayoutRecord, TSpan<const FScriptExportFunction> Declared, FFunction::FNativeFuncPtr Thunk);
}

namespace Lumina::Scripting
{
    // The one thunk every script function is minted with, forwarding the managed instance, the function and the frame to managed.
    RUNTIME_API void ScriptFunctionThunk(const FFunction& Function, void* Context, void* Frame);

    // The same for a script struct's functions, whose context is the struct's memory.
    RUNTIME_API void ScriptStructFunctionThunk(const FFunction& Function, void* Context, void* Frame);

    // Mints an override of Base onto Class whose body is the script's, sharing Base's parameters since they already describe the frame.
    RUNTIME_API FFunction* MintScriptOverride(CScriptClass& Class, const FFunction& Base,
                                             FFunction::FNativeFuncPtr Thunk);

    // Points Function's dispatch straight at the generated managed entry point.
    RUNTIME_API void PublishManagedInvoker(const FFunction& Function, void* Invoker, const int32* Offsets);

    // Drops every published entry point, since the code behind them goes away with the generation.
    RUNTIME_API void ClearManagedInvokers();
}
