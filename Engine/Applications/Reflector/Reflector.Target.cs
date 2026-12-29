using LuminaBuildTool.Configuration;

public class ReflectorTarget : LuminaTargetRules
{
    public ReflectorTarget(TargetInfo Target)
        : base(Target)
    {
        Type = TargetType.Program;
        LaunchModuleName = "Reflector";

        bHostsReflectionGenerators = true;

        // The fixture ReflectorTests loads, small enough to build with every Reflector.
        ExtraModuleNames.Add("ReflectorTestGenerator");

        // One tool for every configuration, so builds of two of them never replace each other's.
        OutputSuffix = string.Empty;
        ConfigurationOverride = BuildConfiguration.Development;

        bLinkTimeCodeGeneration = false;
        bDebugSymbols = true;
    }
}
