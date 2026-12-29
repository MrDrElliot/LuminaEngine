using LuminaBuildTool.Core;
using Xunit;

namespace LuminaBuildTool.Tests;

public sealed class BuildLockTests : IDisposable
{
    private readonly string TempDirectory = Directory.CreateTempSubdirectory("BuildLockTests").FullName;

    public void Dispose()
    {
        Directory.Delete(TempDirectory, recursive: true);
    }

    [Fact]
    public void AcquireFile_SecondAcquireBlocksUntilFirstIsDisposed()
    {
        string LockFile = Path.Combine(TempDirectory, "Shared.lock");
        BuildLock First = BuildLock.AcquireFile(LockFile, "first holder", TimeSpan.FromSeconds(5));

        Task<BuildLock> SecondAcquire = Task.Run(
            () => BuildLock.AcquireFile(LockFile, "second holder", TimeSpan.FromSeconds(5)));

        Assert.False(SecondAcquire.Wait(TimeSpan.FromMilliseconds(500)));

        First.Dispose();

        Assert.True(SecondAcquire.Wait(TimeSpan.FromSeconds(5)));
        SecondAcquire.Result.Dispose();
    }

    [Fact]
    public void AcquireFile_ThrowsBuildExceptionWhenTimeoutElapsesWhileHeld()
    {
        string LockFile = Path.Combine(TempDirectory, "Shared.lock");
        using BuildLock First = BuildLock.AcquireFile(LockFile, "first holder", TimeSpan.FromSeconds(5));

        Assert.Throws<BuildException>(
            () => BuildLock.AcquireFile(LockFile, "second holder", TimeSpan.FromMilliseconds(50)));
    }

    [Fact]
    public void AcquireFile_SaysWhetherItHadToWait()
    {
        string LockFile = Path.Combine(TempDirectory, "Shared.lock");
        BuildLock First = BuildLock.AcquireFile(LockFile, "first holder", TimeSpan.FromSeconds(5));
        Task<BuildLock> SecondAcquire = Task.Run(() => BuildLock.AcquireFile(LockFile, "second holder", TimeSpan.FromSeconds(5)));
        Assert.False(SecondAcquire.Wait(TimeSpan.FromMilliseconds(300)));
        First.Dispose();
        using BuildLock Second = SecondAcquire.Result;

        Assert.False(First.bWaited);
        Assert.True(Second.bWaited);
    }

    [Fact]
    public void AcquireFile_AFolderInTheWayFailsAtOnceInsteadOfWaiting()
    {
        string LockFile = Path.Combine(TempDirectory, "Shared.lock");
        Directory.CreateDirectory(LockFile);

        Task<BuildLock> Acquire = Task.Run(() => BuildLock.AcquireFile(LockFile, "holder", TimeSpan.FromMinutes(5)));

        Assert.True(Task.WaitAny([Acquire], TimeSpan.FromSeconds(5)) == 0);
        Assert.IsType<BuildException>(Acquire.Exception!.InnerException);
    }

    [Fact]
    public void AcquireFile_SucceedsImmediatelyAfterHolderDisposes()
    {
        string LockFile = Path.Combine(TempDirectory, "Shared.lock");
        BuildLock First = BuildLock.AcquireFile(LockFile, "first holder", TimeSpan.FromSeconds(5));
        First.Dispose();

        using BuildLock Second = BuildLock.AcquireFile(LockFile, "second holder", TimeSpan.Zero);
    }
}
