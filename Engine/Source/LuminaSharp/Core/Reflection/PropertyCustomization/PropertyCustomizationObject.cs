using System;

namespace Lumina;

public partial class CPropertyCustomization
{
    // Shown in the row, since drawing again would log the same exception every frame.
    internal override void OnScriptEventFaulted(string Event, Exception Error)
        => SetFault($"{GetType().Name}.{Event} threw {Error.GetType().Name}. {Error.Message}");
}
