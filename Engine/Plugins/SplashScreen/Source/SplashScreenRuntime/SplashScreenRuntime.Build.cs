using LuminaBuildTool.Configuration;

public class SplashScreenRuntime : LuminaModuleRules
{
    public SplashScreenRuntime(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
    }
}
