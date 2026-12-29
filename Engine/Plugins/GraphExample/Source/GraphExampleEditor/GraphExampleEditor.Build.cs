using LuminaBuildTool.Configuration;

// Editor only, stripped from packaged builds.
public class GraphExampleEditor : LuminaModuleRules
{
    public GraphExampleEditor(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
        PublicDependencyModuleNames.Add("Editor");
        PublicDependencyModuleNames.Add("GraphExampleRuntime");

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "ImGui",
        });
    }
}
