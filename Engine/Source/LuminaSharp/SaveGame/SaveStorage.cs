using System;

namespace Lumina;

public partial class CSaveStorage
{
    // A callback that threw will never answer, and a game waiting on the save would wait with it.
    internal override void OnScriptEventFaulted(string Event, Exception Error) => FailCurrent();
}
