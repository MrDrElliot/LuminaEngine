using LuminaBuildTool.Configuration;

public class GraphExampleRuntime : LuminaModuleRules
{
    public GraphExampleRuntime(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
    }
}
