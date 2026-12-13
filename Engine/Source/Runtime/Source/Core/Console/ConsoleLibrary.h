#pragma once

#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "ConsoleLibrary.generated.h"

namespace Lumina
{
    // The console as scripts reach it. Reads of a missing variable or another type return the type's default and sets return false.
    namespace ConsoleVariables
    {
        // A variable the console owns, or the one already registered under the name, so its value survives a script reload. False when the name holds another type.
        FUNCTION()
        RUNTIME_API bool CreateIntVariable(const FString& Name, int32 DefaultValue, const FString& Hint);

        FUNCTION()
        RUNTIME_API bool CreateFloatVariable(const FString& Name, float DefaultValue, const FString& Hint);

        FUNCTION()
        RUNTIME_API bool CreateBoolVariable(const FString& Name, bool DefaultValue, const FString& Hint);

        FUNCTION()
        RUNTIME_API bool CreateStringVariable(const FString& Name, const FString& DefaultValue, const FString& Hint);

        FUNCTION()
        RUNTIME_API bool HasVariable(const FString& Name);

        FUNCTION()
        RUNTIME_API int32 GetInt(const FString& Name);

        FUNCTION()
        RUNTIME_API float GetFloat(const FString& Name);

        FUNCTION()
        RUNTIME_API bool GetBool(const FString& Name);

        FUNCTION()
        RUNTIME_API FString GetString(const FString& Name);

        // Each set runs the variable's OnChange, as typing it at the console does, but does not save it to config.
        FUNCTION()
        RUNTIME_API bool SetInt(const FString& Name, int32 Value);

        FUNCTION()
        RUNTIME_API bool SetFloat(const FString& Name, float Value);

        FUNCTION()
        RUNTIME_API bool SetBool(const FString& Name, bool Value);

        FUNCTION()
        RUNTIME_API bool SetString(const FString& Name, const FString& Value);

        FUNCTION()
        RUNTIME_API bool ResetToDefault(const FString& Name);

        // Any variable's value as the console prints it, or an empty string for an unknown name.
        FUNCTION()
        RUNTIME_API FString GetValueAsString(const FString& Name);

        // Parsed as the console parses a typed value, so "1" sets a bool.
        FUNCTION()
        RUNTIME_API bool SetValueFromString(const FString& Name, const FString& Value);

        FUNCTION()
        RUNTIME_API bool ExecuteCommand(const FString& Name);
    }
}
