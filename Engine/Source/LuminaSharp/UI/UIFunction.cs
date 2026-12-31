using System;
using System.Runtime.InteropServices;

namespace LuminaSharp;

// One argument of a function a page called, as UTF-8.
[StructLayout(LayoutKind.Sequential)]
[NativeLayout("FUIArg")]
internal struct UIArg
{
    public IntPtr Ptr;
    public int Len;
}

// A function a page called in one of its expressions.
[StructLayout(LayoutKind.Sequential)]
[NativeLayout("FUIFunctionCall")]
internal unsafe struct UIFunctionCall
{
    public ulong Call;
    public UIArg* Args;
    public int ArgCount;
    public int Pad;
}

internal sealed unsafe class UIFunctionClosure : ScriptClosure
{
    public required Func<string[], string> Function;

    public override ulong Invoke(ulong Payload)
    {
        UIFunctionCall* Called = (UIFunctionCall*)Payload;
        string[] Arguments = new string[Called->ArgCount];
        for (int Index = 0; Index < Arguments.Length; ++Index)
        {
            Arguments[Index] = Marshal.PtrToStringUTF8(Called->Args[Index].Ptr, Called->Args[Index].Len);
        }
        Lumina.UI.AnswerFunction(Called->Call, Function(Arguments) ?? string.Empty);
        return 0;
    }
}
