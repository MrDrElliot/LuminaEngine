namespace Lumina;

// Handwritten constructors over the reflected SInputActionBinding, since a zeroed one has no scale and a flat response curve.
public partial struct SInputActionBinding
{
    public SInputActionBinding(SKey Key, float Scale = 1.0f, EInputAxisChannel Channel = EInputAxisChannel.X)
    {
        this.Key = Key;
        this.Scale = Scale;
        this.Channel = Channel;
        ResponseExponent = 1.0f;
    }

    public SInputActionBinding(EInputAxisSource Source, EInputAxisChannel Channel = EInputAxisChannel.X, float Scale = 1.0f)
        : this(new SKey(EKeyDevice.None), Scale, Channel)
    {
        this.Source = Source;
    }
}
