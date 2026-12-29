using LuminaBuildTool.Configuration;

public class ReflectionExampleRuntime : LuminaModuleRules
{
    public ReflectionExampleRuntime(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
    }
}
