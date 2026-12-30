using System.Diagnostics;
using System.Text;
using System.Threading.Channels;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;

namespace LuminaBuildTool.Execution;

public sealed class ExecutionResult
{
    public int ActionsExecuted { get; set; }

    /// <summary>Actions the plan expected to run that proved current once their dependencies settled.</summary>
    public int ActionsSkipped { get; set; }

    public int ActionsFailed { get; set; }

    // Dependents of a failed action that never reached a worker.
    public int ActionsBlocked { get; set; }

    public TimeSpan Elapsed { get; set; }

    public bool bSucceeded => ActionsFailed == 0;
}

/// <summary>Runs outdated actions in dependency order, as many at a time as the machine allows.</summary>
public sealed class ActionExecutor
{
    private readonly ActionGraph Graph;

    private readonly ActionHistory History;

    private readonly DependencyCache Dependencies;

    private readonly int MaxParallelism;

    private readonly bool bStopOnFirstError;

    /// <summary>Collects per-action spans when the build was asked for a timeline; null otherwise.</summary>
    private readonly BuildTimeline? Timeline;

    /// <summary>One slot per concurrently runnable action; an exclusive action takes them all.</summary>
    private readonly SemaphoreSlim ParallelSlots;

    /// <summary>Serializes exclusive actions so only one ever drains the slot pool.</summary>
    private readonly SemaphoreSlim ExclusiveGate = new(1, 1);

    private readonly HashSet<BuildAction> Finished = new();

    public ActionExecutor(
        ActionGraph Graph,
        ActionHistory History,
        DependencyCache Dependencies,
        int MaxParallelism,
        bool bStopOnFirstError,
        BuildTimeline? Timeline = null)
    {
        this.Graph = Graph;
        this.History = History;
        this.Dependencies = Dependencies;
        this.MaxParallelism = Math.Max(1, MaxParallelism);
        this.bStopOnFirstError = bStopOnFirstError;
        this.Timeline = Timeline;

        ParallelSlots = new SemaphoreSlim(this.MaxParallelism, this.MaxParallelism);
    }

    // Whether this action's output is current now, readable after a build that failed or was canceled partway.
    public bool HasFinished(BuildAction Action)
    {
        lock (Finished)
        {
            return Finished.Contains(Action);
        }
    }

    public async Task<ExecutionResult> ExecuteAsync(IReadOnlyList<BuildAction> OutdatedActions, CancellationToken Cancellation)
    {
        ExecutionResult Result = new();
        Stopwatch Timer = Stopwatch.StartNew();

        if (OutdatedActions.Count == 0)
        {
            Result.Elapsed = Timer.Elapsed;
            return Result;
        }

        HashSet<BuildAction> Pending = new(OutdatedActions);
        Dictionary<BuildAction, int> RemainingDependencies = new();
        Queue<BuildAction> Ready = new();

        // Dependencies outside the outdated set are already up to date, so they do not block.
        foreach (BuildAction Action in OutdatedActions)
        {
            int Blocking = Graph.GetDependencies(Action).Count(Pending.Contains);
            RemainingDependencies[Action] = Blocking;

            if (Blocking == 0)
            {
                Ready.Enqueue(Action);
            }
        }

        if (Ready.Count == 0)
        {
            throw new BuildException("Every outdated action is blocked, which means the action graph has a cycle.");
        }

        Channel<BuildAction> Queue = Channel.CreateUnbounded<BuildAction>(new UnboundedChannelOptions
        {
            SingleReader = false,
            SingleWriter = false,
        });

        object Gate = new();
        int Total = OutdatedActions.Count;
        int Started = 0;
        int Unfinished = Total;
        bool bStopping = false;

        foreach (BuildAction Action in Ready)
        {
            Queue.Writer.TryWrite(Action);
        }

        // A remaining count of zero marks an action as retired, so it is never counted twice. Runs under Gate.
        void RetireLocked(BuildAction Action, bool bSucceeded)
        {
            Unfinished--;

            foreach (BuildAction Dependent in Graph.GetDependents(Action))
            {
                if (!RemainingDependencies.TryGetValue(Dependent, out int Remaining) || Remaining <= 0)
                {
                    continue;
                }

                if (!bSucceeded)
                {
                    // A failed dependency blocks its dependents, which stops a broken build linking against stale outputs.
                    RemainingDependencies[Dependent] = 0;
                    Result.ActionsBlocked++;
                    RetireLocked(Dependent, bSucceeded: false);
                    continue;
                }

                RemainingDependencies[Dependent] = Remaining - 1;

                if (Remaining - 1 == 0)
                {
                    Queue.Writer.TryWrite(Dependent);
                }
            }
        }

        void Retire(BuildAction Action, bool bSucceeded)
        {
            lock (Gate)
            {
                RemainingDependencies[Action] = 0;
                RetireLocked(Action, bSucceeded);

                if (Unfinished <= 0)
                {
                    Queue.Writer.TryComplete();
                }
            }
        }

        async Task WorkerAsync()
        {
            while (await Queue.Reader.WaitToReadAsync(Cancellation).ConfigureAwait(false))
            {
                while (Queue.Reader.TryRead(out BuildAction? Action))
                {
                    int Index;

                    lock (Gate)
                    {
                        // A completed channel still hands out its buffered actions, so stopping needs its own check.
                        if (bStopping)
                        {
                            return;
                        }

                        Index = ++Started;
                    }

                    bool bSkipped = false;
                    bool bSucceeded = true;

                    try
                    {
                        RefreshLatePrerequisites(Action);

                        // Inputs are final now; catches a dependency that ran but rewrote nothing.
                        if (!ActionGraph.IsOutdated(Action, History, Dependencies, out string Reason))
                        {
                            Log.Verbose("Skipping {0}: still up to date", DescribeAction(Action));
                            bSkipped = true;
                        }
                        else
                        {
                            Log.Info("[{0}/{1}] {2}", Index, Total, DescribeAction(Action));
                            Log.Trace("  because: {0}", Reason);

                            bSucceeded = await RunWithConcurrencyLimitAsync(Action, Cancellation).ConfigureAwait(false);
                        }
                    }
                    catch (OperationCanceledException) when (Cancellation.IsCancellationRequested)
                    {
                        // A killed tool can leave a truncated output whose old fingerprint still matches.
                        InvalidateOutputs(Action);
                        throw;
                    }
                    catch (Exception Ex)
                    {
                        Log.Error("{0}: {1}", DescribeAction(Action), Ex.Message);
                        InvalidateOutputs(Action);
                        bSucceeded = false;
                    }

                    lock (Gate)
                    {
                        if (bSkipped)
                        {
                            Result.ActionsSkipped++;
                        }
                        else if (bSucceeded)
                        {
                            Result.ActionsExecuted++;
                        }
                        else
                        {
                            Result.ActionsFailed++;
                            bStopping |= bStopOnFirstError;
                        }
                    }

                    if (bSucceeded)
                    {
                        lock (Finished)
                        {
                            Finished.Add(Action);
                        }
                    }

                    Retire(Action, bSucceeded);

                    if (!bSucceeded && bStopOnFirstError)
                    {
                        Queue.Writer.TryComplete();
                    }
                }
            }
        }

        Task[] Workers = Enumerable.Range(0, MaxParallelism).Select(_ => WorkerAsync()).ToArray();

        // Cancellation propagates once every worker has settled, so the caller reports it instead of success.
        await Task.WhenAll(Workers).ConfigureAwait(false);

        Result.Elapsed = Timer.Elapsed;

        return Result;
    }

    /// <summary>Applies the action's concurrency requirement.</summary>
    private async Task<bool> RunWithConcurrencyLimitAsync(BuildAction Action, CancellationToken Cancellation)
    {
        if (Action.bCanExecuteInParallel)
        {
            // Blocks while an exclusive action is collecting the pool, so it cannot be starved.
            await ExclusiveGate.WaitAsync(Cancellation).ConfigureAwait(false);
            ExclusiveGate.Release();

            await ParallelSlots.WaitAsync(Cancellation).ConfigureAwait(false);

            try
            {
                return await ExecuteAndRecordAsync(Action, Cancellation).ConfigureAwait(false);
            }
            finally
            {
                ParallelSlots.Release();
            }
        }

        await ExclusiveGate.WaitAsync(Cancellation).ConfigureAwait(false);

        try
        {
            for (int Slot = 0; Slot < MaxParallelism; Slot++)
            {
                await ParallelSlots.WaitAsync(Cancellation).ConfigureAwait(false);
            }

            try
            {
                return await ExecuteAndRecordAsync(Action, Cancellation).ConfigureAwait(false);
            }
            finally
            {
                ParallelSlots.Release(MaxParallelism);
            }
        }
        finally
        {
            ExclusiveGate.Release();
        }
    }

    /// <summary>Times the action for the timeline.</summary>
    private async Task<bool> ExecuteAndRecordAsync(BuildAction Action, CancellationToken Cancellation)
    {
        if (Timeline is null)
        {
            return await ExecuteActionAsync(Action, Cancellation).ConfigureAwait(false);
        }

        TimeSpan Start = Timeline.Now;
        bool bSucceeded = false;

        try
        {
            bSucceeded = await ExecuteActionAsync(Action, Cancellation).ConfigureAwait(false);
            return bSucceeded;
        }
        finally
        {
            Timeline.Record(DescribeAction(Action), Action.Type.ToString(), Start, Timeline.Now - Start, bSucceeded);
        }
    }

    private async Task<bool> ExecuteActionAsync(BuildAction Action, CancellationToken Cancellation)
    {
        PrepareDirectories(Action);
        DateTime StartedUtc = DateTime.UtcNow;

        if (Action.Operation is BuildOperation Operation)
        {
            // Run off the worker so in-process work overlaps like a tool would, instead of one worker draining the queue.
            return await Task.Run(() => ExecuteOperation(Action, Operation, StartedUtc), Cancellation).ConfigureAwait(false);
        }

        WriteResponseFile(Action);

        ProcessResult Process = await ProcessRunner.RunAsync(
            Action.ToolPath,
            Action.Arguments,
            Action.WorkingDirectory,
            Action.EnvironmentOverrides,
            Cancellation,
            Action.StandardInput).ConfigureAwait(false);

        string Output = FilterToolOutput(Action, Process.Output);

        if (Output.Length > 0)
        {
            Log.Raw(Output);
        }

        if (!Process.bSucceeded && !Action.bIgnoreExitCode)
        {
            Log.Error("{0} failed with exit code {1}", DescribeAction(Action), Process.ExitCode);
            InvalidateOutputs(Action);
            return false;
        }

        RecordSuccess(Action, StartedUtc);
        return true;
    }

    /// <summary>Runs an action that does its work in process.</summary>
    private bool ExecuteOperation(BuildAction Action, BuildOperation Operation, DateTime StartedUtc)
    {
        try
        {
            Operation.Execute();
            RecordSuccess(Action, StartedUtc);
            return true;
        }
        catch (Exception Ex) when (Ex is IOException or UnauthorizedAccessException or FileNotFoundException)
        {
            // Recording success on an unverified output freezes a stale file, since the stamp advances and never retries.
            if (Action.bIgnoreExitCode && Operation is CopyFileOperation Copy && Copy.IsAlreadyStaged())
            {
                Log.Verbose(
                    "'{0}' is already up to date on disk; leaving it alone ({1})",
                    Path.GetFileName(Copy.Destination),
                    Ex.Message);

                RecordSuccess(Action, StartedUtc);
                return true;
            }

            if (Action.bIgnoreExitCode)
            {
                // Deliberately not recorded, so the next build retries rather than trusting whatever is on disk.
                Log.Warning("{0} did not complete: {1}", DescribeAction(Action), Ex.Message);
                return true;
            }

            Log.Error("{0} failed: {1}", DescribeAction(Action), Ex.Message);
            return false;
        }
    }

    private static void RefreshLatePrerequisites(BuildAction Action)
    {
        if (Action.DiscoverLatePrerequisites is null)
        {
            return;
        }

        HashSet<FileItem> Known = new(Action.PrerequisiteItems);
        foreach (FileItem Discovered in Action.DiscoverLatePrerequisites())
        {
            if (Known.Add(Discovered))
            {
                Action.PrerequisiteItems.Add(Discovered);
            }
        }
    }

    private void RecordSuccess(BuildAction Action, DateTime StartedUtc)
    {
        // An action writing undeclared files invalidates everything, since they cannot be enumerated.
        if (Action.bWritesUndeclaredOutputs)
        {
            FileItem.InvalidateAll();
        }
        else
        {
            foreach (FileItem Produced in Action.AllProducedItems)
            {
                Produced.Invalidate();
            }
        }

        if (Action.ProducedItems.Count > 0)
        {
            string PrimaryOutput = Action.ProducedItems[0].Location;

            History.RecordCommand(Action.HistoryKey, Action.GetCommandKey());

            // Headers first, since the fingerprint must see the list the compiler just reported, not the previous build's.
            if (Action.DependencyListFile is not null)
            {
                Dependencies.RecordFromCompilerOutput(PrimaryOutput, Action.DependencyListFile, Action.DependencyListFormat);
            }

            if (ActionGraph.WasInputEditedSince(Action, Dependencies, StartedUtc))
            {
                Log.Verbose("An input of {0} was edited while it compiled, so the next build compiles it again", DescribeAction(Action));
                History.Forget(Action.HistoryKey);
                return;
            }

            History.RecordFingerprint(Action.HistoryKey, ActionGraph.ComputeFingerprint(Action, Dependencies));
        }
    }

    /// <summary>Drops cached state for a failed action's outputs so a partial write is never trusted.</summary>
    private void InvalidateOutputs(BuildAction Action)
    {
        foreach (FileItem Produced in Action.AllProducedItems)
        {
            Produced.Invalidate();
            History.Forget(Produced.Location);
            Dependencies.Forget(Produced.Location);
        }

        if (Action.ProducedItems.Count > 0)
        {
            History.Forget(Action.HistoryKey);
        }
    }

    private static void PrepareDirectories(BuildAction Action)
    {
        foreach (FileItem Produced in Action.AllProducedItems)
        {
            PathUtils.EnsureDirectoryForFile(Produced.Location);

            if (Action.bDeleteOutputsBeforeRun && File.Exists(Produced.Location))
            {
                File.Delete(Produced.Location);
                Produced.Invalidate();
            }
        }

        if (Action.WorkingDirectory.Length > 0)
        {
            PathUtils.EnsureDirectory(Action.WorkingDirectory);
        }

        Action.BeforeRun?.Invoke();

        // A dependency list left over from an earlier build must never be mistaken for this run's.
        if (Action.DependencyListFile is not null && File.Exists(Action.DependencyListFile))
        {
            File.Delete(Action.DependencyListFile);
        }
    }

    internal static void WriteResponseFile(BuildAction Action)
    {
        if (Action.ResponseFilePath is null || Action.ResponseFileContents is null)
        {
            return;
        }

        PathUtils.EnsureDirectoryForFile(Action.ResponseFilePath);

        // Without the mark cl and link read the file in the machine's codepage, so no path with an accent in it opens.
        File.WriteAllText(Action.ResponseFilePath, Action.ResponseFileContents, new UTF8Encoding(encoderShouldEmitUTF8Identifier: OperatingSystem.IsWindows()));
    }

    /// <summary>Strips the filename cl.exe echoes, which would otherwise double every compile line.</summary>
    private static string FilterToolOutput(BuildAction Action, string Output)
    {
        if (Action.Type != ActionType.Compile || Output.Length == 0 || Action.EchoedInputName.Length == 0)
        {
            return Output;
        }

        string[] Lines = Output.Split('\n');
        StringBuilder Filtered = new(Output.Length);

        foreach (string Line in Lines)
        {
            string Trimmed = Line.TrimEnd('\r');

            if (Trimmed.Equals(Action.EchoedInputName, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (Trimmed.Length > 0)
            {
                Filtered.AppendLine(Trimmed);
            }
        }

        return Filtered.ToString();
    }

    private static string DescribeAction(BuildAction Action)
    {
        return Action.Type switch
        {
            ActionType.Compile or ActionType.ResourceCompile => $"Compile {Action.ModuleName}: {Action.StatusText}",
            ActionType.Link => $"Link {Action.StatusText}",
            ActionType.Archive => $"Archive {Action.StatusText}",
            ActionType.Generate => $"Generate {Action.ModuleName}: {Action.StatusText}",
            _ => $"{Action.Type} {Action.StatusText}",
        };
    }
}
