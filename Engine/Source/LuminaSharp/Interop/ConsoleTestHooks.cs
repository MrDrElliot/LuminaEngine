using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Lumina;

namespace LuminaSharp;

// Drives ConsoleVar from a native test, which checks what C# wrote through the registry.
internal static class ConsoleTestHooks
{
    // Zero when every step held, otherwise the number of the first one that failed.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_ConsoleVarScript()
    {
        var Speed = new ConsoleVar<float>("Test.Script.Speed", 2.5f, "Created by a script test");
        if (Speed.Value != 2.5f)
        {
            return 1;
        }
        Speed.Value = 4.0f;

        var Label = new ConsoleVar<string>("Test.Script.Label", "start");
        if (Label.Value != "start")
        {
            return 2;
        }
        Label.Value = "from C#";

        var Reloaded = new ConsoleVar<float>("Test.Script.Speed", 9.0f);
        if (Reloaded.Value != 4.0f)
        {
            return 3;
        }

        try
        {
            _ = new ConsoleVar<int>("Test.Script.Speed", 1);
            return 4;
        }
        catch (InvalidOperationException)
        {
        }

        var Count = new ConsoleVar<int>("Test.Script.Count", 3);
        Count.Value = 7;
        var Flag = new ConsoleVar<bool>("Test.Script.Flag", false);
        Flag.Value = true;
        if (Count.Value != 7 || !Flag)
        {
            return 5;
        }

        Count.ResetToDefault();
        return Count.Value == 3 ? 0 : 6;
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static float Test_ConsoleVarReadSpeed()
    {
        return new ConsoleVar<float>("Test.Script.Speed", 0.0f).Value;
    }
}
