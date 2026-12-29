using LuminaBuildTool.Configuration;

public class GameplayExtrasRuntime : LuminaModuleRules
{
    public GameplayExtrasRuntime(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
    }
}
