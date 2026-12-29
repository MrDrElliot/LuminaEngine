using LuminaBuildTool.Configuration;

public class SplashScreenEditor : LuminaModuleRules
{
    public SplashScreenEditor(TargetInfo Target)
        : base(Target)
    {
        bEnableReflection = false;

        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");

        PublicSystemLibraries.Add("dwmapi");
    }
}
