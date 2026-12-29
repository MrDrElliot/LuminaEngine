using LuminaBuildTool.Configuration;

// Loaded in both the editor and a packaged game. Gameplay lives here: components, systems and
// reflected types.
public class $RUNTIMEMODULE : LuminaModuleRules
{
    public $RUNTIMEMODULE(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
    }
}
