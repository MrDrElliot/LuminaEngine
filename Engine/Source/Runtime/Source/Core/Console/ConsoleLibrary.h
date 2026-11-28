#pragma once

#include "Containers/String.h"
#include "Core/Object/FunctionLibrary.h"
#include "Core/Object/ObjectMacros.h"
#include "ConsoleLibrary.generated.h"

namespace Lumina
{
    // The console as scripts reach it. Reads of a missing variable or another type return the type's default and sets return false.
    REFLECT()
    class RUNTIME_API CConsoleLibrary : public CFunctionLibrary
    {
        GENERATED_BODY()

    public:

        // A variable the console owns, or the one already registered under the name, so its value survives a script reload. False when the name holds another type.
        FUNCTION()
        static bool CreateIntVariable(const FString& Name, int32 DefaultValue, const FString& Hint);

        FUNCTION()
        static bool CreateFloatVariable(const FString& Name, float DefaultValue, const FString& Hint);

        FUNCTION()
        static bool CreateBoolVariable(const FString& Name, bool DefaultValue, const FString& Hint);

        FUNCTION()
        static bool CreateStringVariable(const FString& Name, const FString& DefaultValue, const FString& Hint);

        FUNCTION()
        static bool HasVariable(const FString& Name);

        FUNCTION()
        static int32 GetInt(const FString& Name);

        FUNCTION()
        static float GetFloat(const FString& Name);

        FUNCTION()
        static bool GetBool(const FString& Name);

        FUNCTION()
        static FString GetString(const FString& Name);

        // Each set runs the variable's OnChange, as typing it at the console does, but does not save it to config.
        FUNCTION()
        static bool SetInt(const FString& Name, int32 Value);

        FUNCTION()
        static bool SetFloat(const FString& Name, float Value);

        FUNCTION()
        static bool SetBool(const FString& Name, bool Value);

        FUNCTION()
        static bool SetString(const FString& Name, const FString& Value);

        FUNCTION()
        static bool ResetToDefault(const FString& Name);

        // Any variable's value as the console prints it, or an empty string for an unknown name.
        FUNCTION()
        static FString GetValueAsString(const FString& Name);

        // Parsed as the console parses a typed value, so "1" sets a bool.
        FUNCTION()
        static bool SetValueFromString(const FString& Name, const FString& Value);

        FUNCTION()
        static bool ExecuteCommand(const FString& Name);
    };
}
