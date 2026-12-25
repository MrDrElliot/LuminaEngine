using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Lumina;

namespace LuminaSharp;

// Defines input from a script for a native test, which checks what reached the action map.
internal static class InputTestHooks
{
    // Zero when every step held, otherwise the number of the first one that failed.
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_InputDefine()
    {
        using var Dash = new TOwnedStruct<SInputActionDefinition>();
        if (Dash.Value.Sensitivity != 1.0f || Dash.Value.TapTime != 0.2f)
        {
            return 1;
        }
        if (Lumina.Input.DefineAction(Dash))
        {
            return 2;
        }

        Dash.Value.Name = "Test.Script.Dash";
        Dash.Value.BufferTime = 0.25f;
        Dash.Value.Bindings.Add(new SInputActionBinding(new SKey(EKey.F, bCtrl: true)));
        Dash.Value.Bindings.Add(new SInputActionBinding(new SKey(EGamepadButton.FaceBottom)));
        if (!Lumina.Input.DefineAction(Dash))
        {
            return 3;
        }

        using var Look = new TOwnedStruct<SInputActionDefinition>();
        Look.Value.Name = "Test.Script.Look";
        Look.Value.Type = EInputActionType.Axis2D;
        Look.Value.Sensitivity = 0.5f;
        Look.Value.Bindings.Add(new SInputActionBinding(EInputAxisSource.MouseX));
        Look.Value.Bindings.Add(new SInputActionBinding(EInputAxisSource.MouseY, EInputAxisChannel.Y, -1.0f));
        if (!Lumina.Input.DefineAction(Look))
        {
            return 4;
        }

        using var Menu = new TOwnedStruct<SInputMappingContext>();
        Menu.Value.Name = "Test.Script.Menu";
        Menu.Value.Actions.Add("Test.Script.Look");
        if (!Menu.Value.bBlockLower || !Lumina.Input.DefineMappingContext(Menu))
        {
            return 5;
        }

        return new SInputAction("Test.Script.Dash").IsBound && new SInputAxis("Test.Script.Look").IsBound ? 0 : 6;
    }

    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_InputRemove()
    {
        if (!Lumina.Input.RemoveAction("Test.Script.Dash") || !Lumina.Input.RemoveAction("Test.Script.Look")
            || !Lumina.Input.RemoveMappingContext("Test.Script.Menu"))
        {
            return 1;
        }
        return new SInputAction("Test.Script.Dash").IsBound || Lumina.Input.RemoveAction("Test.Script.Dash") ? 2 : 0;
    }
}
