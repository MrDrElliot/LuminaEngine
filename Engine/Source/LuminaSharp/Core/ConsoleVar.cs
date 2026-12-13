using System;
using System.Runtime.CompilerServices;

namespace Lumina;

// Mirrors TConsoleVar. The console owns the value, so a script reload finds the one it registered and keeps what was typed.
public sealed class ConsoleVar<T>
{
    public string Name { get; }

    public ConsoleVar(string Name, T DefaultValue, string Hint = "")
    {
        this.Name = Name;
        bool bRegistered;
        if (typeof(T) == typeof(int))
        {
            bRegistered = ConsoleVariables.CreateIntVariable(Name, Unsafe.As<T, int>(ref DefaultValue), Hint);
        }
        else if (typeof(T) == typeof(float))
        {
            bRegistered = ConsoleVariables.CreateFloatVariable(Name, Unsafe.As<T, float>(ref DefaultValue), Hint);
        }
        else if (typeof(T) == typeof(bool))
        {
            bRegistered = ConsoleVariables.CreateBoolVariable(Name, Unsafe.As<T, bool>(ref DefaultValue), Hint);
        }
        else if (typeof(T) == typeof(string))
        {
            bRegistered = ConsoleVariables.CreateStringVariable(Name, (string?)(object?)DefaultValue ?? "", Hint);
        }
        else
        {
            throw new NotSupportedException($"Console variable '{Name}' must be int, float, bool or string, not {typeof(T).Name}.");
        }

        if (!bRegistered)
        {
            throw new InvalidOperationException($"Console variable '{Name}' is already registered with another type.");
        }
    }

    // Each set runs the variable's OnChange, as typing it at the console does.
    public T Value
    {
        get
        {
            if (typeof(T) == typeof(int))
            {
                int Read = ConsoleVariables.GetInt(Name);
                return Unsafe.As<int, T>(ref Read);
            }
            if (typeof(T) == typeof(float))
            {
                float Read = ConsoleVariables.GetFloat(Name);
                return Unsafe.As<float, T>(ref Read);
            }
            if (typeof(T) == typeof(bool))
            {
                bool Read = ConsoleVariables.GetBool(Name);
                return Unsafe.As<bool, T>(ref Read);
            }
            return (T)(object)ConsoleVariables.GetString(Name);
        }
        set
        {
            if (typeof(T) == typeof(int))
            {
                ConsoleVariables.SetInt(Name, Unsafe.As<T, int>(ref value));
            }
            else if (typeof(T) == typeof(float))
            {
                ConsoleVariables.SetFloat(Name, Unsafe.As<T, float>(ref value));
            }
            else if (typeof(T) == typeof(bool))
            {
                ConsoleVariables.SetBool(Name, Unsafe.As<T, bool>(ref value));
            }
            else
            {
                ConsoleVariables.SetString(Name, (string?)(object?)value ?? "");
            }
        }
    }

    public void ResetToDefault() => ConsoleVariables.ResetToDefault(Name);

    public static implicit operator T(ConsoleVar<T> Variable) => Variable.Value;

    public override string ToString() => $"{Name} = {ConsoleVariables.GetValueAsString(Name)}";
}
