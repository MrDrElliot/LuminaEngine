using LuminaBuildTool.Configuration;

public class SplashScreenEditor : LuminaModuleRules
{
    public SplashScreenEditor(TargetInfo Target)
        : base(Target)
    {
        BinaryType = ModuleBinaryType.SharedLibrary;
        HostType = ModuleHostType.Editor;

        bEnableReflection = false;

        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");

        PublicSystemLibraries.Add("dwmapi");
    }
}
