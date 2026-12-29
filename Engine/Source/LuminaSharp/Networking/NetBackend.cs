using LuminaSharp;

namespace Lumina;

// A project's own netcode. Derive one class and turn the Networking plugin off, and every game world runs on it.
public partial class CNetBackend
{
    // The level now playing, which changes as the backend moves on to the next one.
    protected CWorld World => GetWorld();
}

public unsafe partial class CNetSubsystem
{
    // The project's backend when it is a T, or null.
    public T? GetBackend<T>() where T : CNetBackend => GetBackend() as T;
}
