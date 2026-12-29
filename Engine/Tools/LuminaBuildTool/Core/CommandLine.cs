namespace LuminaBuildTool.Core;

/// <summary>Parses "Mode Positional... -Flag -Key=Value" argument lists. Keys are case insensitive.</summary>
public sealed class CommandLine
{
    private readonly Dictionary<string, string> OptionValues = new(StringComparer.OrdinalIgnoreCase);

    private readonly List<string> Positionals = new();

    private readonly List<string> Forwarded = new();

    public CommandLine(IEnumerable<string> Args)
    {
        bool bForwarding = false;

        foreach (string Arg in Args)
        {
            if (Arg.Length == 0)
            {
                continue;
            }

            // Everything past a bare "--" goes to the launched process; the editor has flags that collide.
            if (bForwarding)
            {
                Forwarded.Add(Arg);
                continue;
            }

            if (Arg == "--")
            {
                bForwarding = true;
                continue;
            }

            if (SplitOption(Arg) is (string Name, string Value))
            {
                OptionValues[Name] = Value;
            }
            else
            {
                Positionals.Add(Arg);
            }
        }
    }

    public IReadOnlyDictionary<string, string> Options => OptionValues;

    // Null for a positional. A leading slash is an option on Windows alone, since every absolute path starts with one elsewhere.
    public static (string Name, string Value)? SplitOption(string Arg)
    {
        if (Arg.Length == 0 || !(Arg[0] == '-' || (Arg[0] == '/' && OperatingSystem.IsWindows())))
        {
            return null;
        }

        string Body = Arg.Substring(1).TrimStart('-');
        int Split = Body.IndexOfAny(new[] { '=', ':' });

        return Split < 0 ? (Body, "true") : (Body.Substring(0, Split), Body.Substring(Split + 1).Trim('"'));
    }

    public IReadOnlyList<string> Arguments => Positionals;

    // A copy with one option set, for a mode that drives another mode with an adjusted request.
    public CommandLine WithOption(string Name, string Value)
    {
        CommandLine Copy = new(Array.Empty<string>());
        Copy.Positionals.AddRange(Positionals);
        Copy.Forwarded.AddRange(Forwarded);
        foreach ((string Key, string Existing) in OptionValues)
        {
            Copy.OptionValues[Key] = Existing;
        }
        Copy.OptionValues[Name] = Value;
        return Copy;
    }

    /// <summary>Arguments that followed a bare "--", passed through untouched.</summary>
    public IReadOnlyList<string> ForwardedArguments => Forwarded;

    // The options as arguments again, minus the names given, for a mode that reruns the tool elsewhere.
    public IEnumerable<string> OptionArguments(params string[] Except)
    {
        return OptionValues.Where(Pair => !Except.Contains(Pair.Key, StringComparer.OrdinalIgnoreCase))
            .Select(Pair => Pair.Value == "true" ? $"-{Pair.Key}" : $"-{Pair.Key}={Pair.Value}");
    }

    public string? GetPositional(int Index) => Index < Positionals.Count ? Positionals[Index] : null;

    public bool HasFlag(string Name) => GetBool(Name, false);

    public string? GetString(string Name) => OptionValues.TryGetValue(Name, out string? Value) ? Value : null;

    public string GetString(string Name, string Default) => GetString(Name) ?? Default;

    public bool GetBool(string Name, bool Default)
    {
        string? Value = GetString(Name);

        if (Value is null)
        {
            return Default;
        }

        if (Value.Equals("true", StringComparison.OrdinalIgnoreCase)
            || Value.Equals("1", StringComparison.Ordinal)
            || Value.Equals("on", StringComparison.OrdinalIgnoreCase)
            || Value.Equals("yes", StringComparison.OrdinalIgnoreCase))
        {
            return true;
        }

        if (Value.Equals("false", StringComparison.OrdinalIgnoreCase)
            || Value.Equals("0", StringComparison.Ordinal)
            || Value.Equals("off", StringComparison.OrdinalIgnoreCase)
            || Value.Equals("no", StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        throw new BuildException($"'-{Name}={Value}' is not a valid boolean.");
    }

    public int GetInt(string Name, int Default)
    {
        string? Value = GetString(Name);

        if (Value is null)
        {
            return Default;
        }

        if (!int.TryParse(Value, out int Parsed))
        {
            throw new BuildException($"'-{Name}={Value}' is not a valid integer.");
        }

        return Parsed;
    }

    public TEnum GetEnum<TEnum>(string Name, TEnum Default) where TEnum : struct, Enum
    {
        string? Value = GetString(Name);

        if (Value is null)
        {
            return Default;
        }

        if (!EnumUtils.TryParseStrict(Value, out TEnum Parsed))
        {
            throw new BuildException($"'{Value}' is not a valid {typeof(TEnum).Name}. Valid values: {string.Join(", ", Enum.GetNames<TEnum>())}");
        }

        return Parsed;
    }
}
