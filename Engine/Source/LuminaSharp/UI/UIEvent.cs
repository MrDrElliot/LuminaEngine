using System;
using System.Runtime.InteropServices;

namespace LuminaSharp;

// Mirrors Lumina::FUIEventData byte for byte.
[NativeLayout("FUIEventData")]
[StructLayout(LayoutKind.Sequential)]
internal struct UIEventData
{
    public int Id;
    public int Phase;
    public Lumina.SUIElement CurrentElement;
    public Lumina.SUIElement TargetElement;
    public float MouseX;
    public float MouseY;
    public int MouseButton;
    public int KeyIdentifier;
    public int Modifiers;
    public int TextLen;
    public IntPtr Text;
    public Lumina.SUIElement DraggedElement;
    public float WheelX;
    public float WheelY;
}

// Mirrors Lumina::EUIEvent.
public enum UIEventType
{
    Invalid = 0,
    MouseDown, MouseScroll, MouseOver, MouseOut, Focus, Blur,
    KeyDown, KeyUp, TextInput, MouseUp, Click, DoubleClick,
    Load, Unload, Show, Hide, MouseMove,
    DragMove, Drag, DragStart, DragOver, DragDrop, DragOut, DragEnd, HandleDrag,
    Resize, Scroll, AnimationEnd, TransitionEnd,
    Change, Submit, TabChange,
}

// A read-only snapshot that is not valid past the handler.
public readonly struct UIEvent
{
    private readonly ulong World;
    private readonly UIEventData Data;

    internal UIEvent(ulong World, UIEventData Data)
    {
        this.World = World;
        this.Data = Data;
    }

    public UIEventType Type => (UIEventType)Data.Id;

    // The deepest element the event originated on.
    public ref readonly UIElement Target => ref UIElement.Hold(new(World, Data.TargetElement));

    // The element the listener is attached to, where bubbling currently is.
    public ref readonly UIElement Current => ref UIElement.Hold(new(World, Data.CurrentElement));

    // 0 left, 1 right, 2 middle, or -1 for a non-mouse event.
    public int MouseButton => Data.MouseButton;

    // Cursor position in the document's layout space, 0 for a non-mouse event.
    public float MouseX => Data.MouseX;

    public float MouseY => Data.MouseY;

    // The key that was pressed or released, 0 for a non-key event.
    public Lumina.EKey Key => (Lumina.EKey)Data.KeyIdentifier;

    // The same as a number.
    public int KeyIdentifier => Data.KeyIdentifier;

    // What was typed, the new value of a control, the property that is done changing or what a custom event was sent with.
    public string Text => Data.Text == IntPtr.Zero ? string.Empty : Marshal.PtrToStringUTF8(Data.Text, Data.TextLen);

    // In lines, for a scroll of the mouse wheel.
    public float WheelX => Data.WheelX;

    public float WheelY => Data.WheelY;

    // What is being dragged, invalid outside of a drag.
    public ref readonly UIElement Dragged => ref UIElement.Hold(new(World, Data.DraggedElement));

    // What a named field was filled in with when a form is submitted, empty otherwise.
    public string GetValue(string Field) => Lumina.UI.GetSubmittedValue(Data.TargetElement, Field);

    public bool Ctrl  => (Data.Modifiers & 0x1) != 0;
    public bool Shift => (Data.Modifiers & 0x2) != 0;
    public bool Alt   => (Data.Modifiers & 0x4) != 0;
    public bool Meta  => (Data.Modifiers & 0x8) != 0;
}
