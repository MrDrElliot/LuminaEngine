using System;

namespace Lumina;

public partial class CPackageStep
{
    public void AddAsset(string Path) => AddAsset(Path, "");

    // Reported as an error, since a step that never finished must not let the package pass.
    internal override void OnScriptEventFaulted(string Event, Exception Error)
        => AddError($"{Event} threw {Error.GetType().Name}. {Error.Message}");
}
