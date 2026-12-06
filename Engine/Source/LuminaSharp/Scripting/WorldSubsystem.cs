using LuminaSharp;

namespace Lumina;

// A service owned by one world, and the place world scoped gameplay data belongs.
public partial class CWorldSubsystem
{
    private CWorld? CachedWorld;

    // Valid from OnInitialize onwards. A subsystem keeps its world for life, so only the first read crosses.
    protected CWorld World => CachedWorld ??= GetWorld();
}
