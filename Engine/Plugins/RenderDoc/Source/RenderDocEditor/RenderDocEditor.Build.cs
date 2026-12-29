using LuminaBuildTool.Configuration;

public class RenderDocEditor : LuminaModuleRules
{
    public RenderDocEditor(TargetInfo Target)
        : base(Target)
    {
        bEnableReflection = false;

        PublicIncludePaths.Add(".");

        // RenderDoc is public because the module header holds the API table type.
        PublicDependencyModuleNames.AddRange(new[] { "Runtime", "RenderDoc" });

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "Editor",
        });
    }
}
