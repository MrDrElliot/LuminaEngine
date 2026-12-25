using System;

namespace Lumina;

public partial class CAssetValidator
{
    // Reported as an error, since a check that never finished must not pass the asset.
    internal override void OnScriptEventFaulted(string Event, Exception Error)
        => AddError($"{GetType().Name} threw {Error.GetType().Name}, so the asset was not checked. {Error.Message}");
}
