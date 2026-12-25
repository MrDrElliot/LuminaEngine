namespace Lumina;

// Handwritten constructors over the reflected SKey, since a zeroed one names a real key on every device instead of none.
public partial struct SKey
{
    internal SKey(EKeyDevice Device)
    {
        this.Device = Device;
        Key = EKey.Num;
        MouseButton = EMouseKey.Num;
        GamepadButton = EGamepadButton.Num;
    }

    public SKey(EKey Key, bool bCtrl = false, bool bShift = false, bool bAlt = false)
        : this(EKeyDevice.Keyboard)
    {
        this.Key = Key;
        this.bCtrl = bCtrl;
        this.bShift = bShift;
        this.bAlt = bAlt;
    }

    public SKey(EMouseKey Button)
        : this(EKeyDevice.Mouse)
    {
        MouseButton = Button;
    }

    public SKey(EGamepadButton Button)
        : this(EKeyDevice.Gamepad)
    {
        GamepadButton = Button;
    }
}
