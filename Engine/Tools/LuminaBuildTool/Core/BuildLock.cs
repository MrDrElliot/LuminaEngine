namespace LuminaBuildTool.Core;

/// <summary>Serializes builds that would write the same output, across processes.</summary>
public sealed class BuildLock : IDisposable
{
    /// <summary>An exclusively opened file rather than a named mutex.</summary>
    private readonly FileStream Handle;

    private BuildLock(FileStream Handle, bool bWaited)
    {
        this.Handle = Handle;
        this.bWaited = bWaited;
    }

    // Another process held the lock first, so files looked at before now may have changed since.
    public bool bWaited { get; }

    /// <summary>Acquires the lock guarding one shared resource, waiting for whoever already holds it.</summary>
    /// <param name="OutputRoot">Root the lock file is stored under.</param>
    /// <param name="Key">Identifies the shared resource. Two builds with the same key serialize.</param>
    /// <param name="Description">What the caller is waiting for, shown once if it has to wait.</param>
    public static BuildLock Acquire(
        string OutputRoot,
        string Key,
        string Description,
        TimeSpan Timeout,
        CancellationToken Cancellation = default)
    {
        string LockDirectory = Path.Combine(OutputRoot, "Intermediates", "BuildTool", "Locks");
        return AcquireFile(
            Path.Combine(LockDirectory, ContentHash.OfString(Key.ToLowerInvariant()) + ".lock"), Description, Timeout, Cancellation);
    }

    // Locks on the given file itself, for state shared by every engine on the machine.
    public static BuildLock AcquireFile(
        string LockFile,
        string Description,
        TimeSpan Timeout,
        CancellationToken Cancellation = default)
    {
        PathUtils.EnsureDirectoryForFile(LockFile);

        DateTime Deadline = DateTime.UtcNow + Timeout;
        bool bReportedWait = false;

        while (true)
        {
            Cancellation.ThrowIfCancellationRequested();

            try
            {
                FileStream Handle = new(
                    LockFile,
                    FileMode.OpenOrCreate,
                    FileAccess.ReadWrite,
                    FileShare.None);

                return new BuildLock(Handle, bReportedWait);
            }
            catch (IOException Ex) when (IsHeldElsewhere(Ex))
            {
                if (DateTime.UtcNow >= Deadline)
                {
                    throw new BuildException(
                        $"Timed out waiting for {Description}. Close the other build, or wait for it to complete.");
                }

                if (!bReportedWait)
                {
                    Log.Info("Waiting for {0}...", Description);
                    bReportedWait = true;
                }

                Thread.Sleep(250);
            }
            catch (Exception Ex) when (Ex is IOException or UnauthorizedAccessException)
            {
                throw new BuildException($"Could not create the build lock at '{LockFile}': {Ex.Message}");
            }
        }
    }

    // The sharing and lock violations on Windows, and EAGAIN and EWOULDBLOCK on Linux and macOS.
    private static bool IsHeldElsewhere(IOException Ex) => (Ex.HResult & 0xFFFF) is 32 or 33 or 11 or 35;

    public void Dispose()
    {
        Handle.Dispose();
    }
}
