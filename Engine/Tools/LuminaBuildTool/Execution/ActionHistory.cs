using System.Collections.Concurrent;
using LuminaBuildTool.Core;
using LuminaBuildTool.Graph;

namespace LuminaBuildTool.Execution;

public sealed class ActionHistoryData
{
    /// <summary>Output file to the command key that produced it.</summary>
    public Dictionary<string, string> CommandKeys { get; set; } = new();

    /// <summary>Output file to a fingerprint of that file and every input, taken when it was last produced successfully.</summary>
    public Dictionary<string, string> Fingerprints { get; set; } = new();
}

/// <summary>Remembers the exact command that produced each output.</summary>
public sealed class ActionHistory
{
    private readonly Func<string, string> ResolveHistoryFile;

    private readonly string[] KnownFiles;

    private readonly ConcurrentDictionary<string, string> CommandKeys = new(StringComparer.OrdinalIgnoreCase);

    private readonly ConcurrentDictionary<string, string> Fingerprints = new(StringComparer.OrdinalIgnoreCase);

    private bool bDirty;

    private ActionHistory(Func<string, string> ResolveHistoryFile, string[] KnownFiles)
    {
        this.ResolveHistoryFile = ResolveHistoryFile;
        this.KnownFiles = KnownFiles;
    }

    public static ActionHistory Load(string HistoryFile)
    {
        return Load(new[] { HistoryFile }, _ => HistoryFile);
    }

    // Save writes each output's record back to the file the resolver picks for it.
    public static ActionHistory Load(IReadOnlyList<string> HistoryFiles, Func<string, string> ResolveHistoryFile)
    {
        string[] Distinct = HistoryFiles.Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        ActionHistory History = new(ResolveHistoryFile, Distinct);
        int Dropped = 0;

        foreach (string HistoryFile in Distinct)
        {
            ActionHistoryData? Data = JsonStore.Load<ActionHistoryData>(HistoryFile);

            if (Data is null)
            {
                continue;
            }

            Dropped += LoadExisting(Data.CommandKeys, History.CommandKeys)
                + LoadExisting(Data.Fingerprints, History.Fingerprints);
        }

        if (Dropped > 0)
        {
            // Marked dirty so the pruned form is written back, rather than orphans being reloaded and re-dropped each build.
            History.bDirty = true;
            Log.Verbose("Dropped {0} action history entries for outputs that no longer exist", Dropped);
        }

        return History;
    }

    private static int LoadExisting(Dictionary<string, string> Recorded, ConcurrentDictionary<string, string> Into)
    {
        int Dropped = 0;

        foreach ((string Output, string Value) in Recorded)
        {
            if (!File.Exists(BuildAction.OutputOf(Output)))
            {
                Dropped++;
                continue;
            }

            Into[Output] = Value;
        }

        return Dropped;
    }

    public void Save()
    {
        if (!bDirty)
        {
            return;
        }

        Dictionary<string, ActionHistoryData> DataByFile = new(StringComparer.OrdinalIgnoreCase);

        foreach (string HistoryFile in KnownFiles)
        {
            DataByFile[HistoryFile] = new();
        }

        ActionHistoryData DataFor(string Output)
        {
            string HistoryFile = ResolveHistoryFile(Output);
            return DataByFile.TryGetValue(HistoryFile, out ActionHistoryData? Data) ? Data : DataByFile[HistoryFile] = new();
        }

        foreach ((string Output, string Key) in CommandKeys.OrderBy(P => P.Key, StringComparer.OrdinalIgnoreCase))
        {
            DataFor(Output).CommandKeys[Output] = Key;
        }

        foreach ((string Output, string Fingerprint) in Fingerprints.OrderBy(P => P.Key, StringComparer.OrdinalIgnoreCase))
        {
            DataFor(Output).Fingerprints[Output] = Fingerprint;
        }

        foreach ((string HistoryFile, ActionHistoryData Data) in DataByFile)
        {
            JsonStore.Save(HistoryFile, Data);
        }

        bDirty = false;
    }

    /// <summary>True when the recorded command for this output differs from the one about to run.</summary>
    public bool HasCommandChanged(string OutputFile, string CommandKey)
    {
        return !CommandKeys.TryGetValue(OutputFile, out string? Recorded) || Recorded != CommandKey;
    }

    public void RecordCommand(string OutputFile, string CommandKey)
    {
        CommandKeys[OutputFile] = CommandKey;
        bDirty = true;
    }

    /// <summary>Records the output as written and the exact set of inputs it came from.</summary>
    public void RecordFingerprint(string OutputFile, string Fingerprint)
    {
        Fingerprints[OutputFile] = Fingerprint;
        bDirty = true;
    }

    /// <summary>True when nothing is recorded for this output, or it or an input is not the file on disk now.</summary>
    public bool HasFingerprintChanged(string OutputFile, string Fingerprint)
    {
        return !Fingerprints.TryGetValue(OutputFile, out string? Recorded) || Recorded != Fingerprint;
    }

    public string GetFingerprint(string OutputFile)
    {
        return Fingerprints.TryGetValue(OutputFile, out string? Recorded) ? Recorded : string.Empty;
    }

    public void Forget(string OutputFile)
    {
        bool bRemoved = CommandKeys.TryRemove(OutputFile, out _);
        bRemoved |= Fingerprints.TryRemove(OutputFile, out _);

        if (bRemoved)
        {
            bDirty = true;
        }
    }
}
