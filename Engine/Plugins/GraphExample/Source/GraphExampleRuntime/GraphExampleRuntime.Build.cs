using LuminaBuildTool.Configuration;

public class GraphExampleRuntime : LuminaModuleRules
{
    public GraphExampleRuntime(TargetInfo Target)
        : base(Target)
    {
        BinaryType = ModuleBinaryType.SharedLibrary;
        HostType = ModuleHostType.Runtime;

        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
    }
}
