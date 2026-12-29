using LuminaBuildTool.Configuration;

public class DLSSRuntime : LuminaModuleRules
{
    public DLSSRuntime(TargetInfo Target)
        : base(Target)
    {
        // No reflected types, and skipping the generator keeps it out of the NGX headers.
        bEnableReflection = false;

        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "DLSS",
            "Vulkan",
        });
    }
}
