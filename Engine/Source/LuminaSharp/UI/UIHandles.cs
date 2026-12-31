using System;
using System.Runtime.InteropServices;
using LuminaSharp;

namespace Lumina;

// Hand-written halves of the Reflector's UI handle mirrors, so validity reads off the type itself.

public partial struct SUIDocument
{
    public bool IsValid => Handle != 0;
}

public partial struct SUIElement
{
    public bool IsValid => Handle != 0;
}

public partial struct SUIEventListener
{
    public bool IsValid => Handle != 0;
}

public partial struct SUIDataModel
{
    public bool IsValid => Handle != 0;
}

public partial class CUISubsystem
{
    // Pages call it as {{ Name(Value) }} or {{ Value | Name }}. Add it before loading the pages that use it.
    public void AddFunction(string Name, Func<string[], string> Function)
        => AddScriptFunction(Name, ScriptCallback.Bind(new UIFunctionClosure { Function = Function }));

    public void AddFunction(string Name, Func<string, string> Function)
        => AddFunction(Name, Arguments => Function(Arguments.Length > 0 ? Arguments[0] : string.Empty));
}
