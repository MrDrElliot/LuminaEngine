using LuminaBuildTool.Configuration;

// Editor only, stripped from packaged builds.
public class $EDITORMODULE : LuminaModuleRules
{
    public $EDITORMODULE(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
        PublicDependencyModuleNames.Add("Editor");
        PublicDependencyModuleNames.Add("$RUNTIMEMODULE");

        PrivateDependencyModuleNames.Add("ImGui");
    }
}
