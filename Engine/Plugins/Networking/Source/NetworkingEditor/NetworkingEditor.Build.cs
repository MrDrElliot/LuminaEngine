using LuminaBuildTool.Configuration;

public class NetworkingEditor : LuminaModuleRules
{
    public NetworkingEditor(TargetInfo Target)
        : base(Target)
    {
        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.Add("Runtime");
        PublicDependencyModuleNames.Add("Editor");

        // The netcode this tooling inspects. Nothing in the engine's own Editor module depends on it.
        PublicDependencyModuleNames.Add("NetworkingRuntime");

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "ImGui",
            "Tracy",
        });

        // The tests record a host and client of the runtime's own.
        TestDependencyModuleNames.AddRange(new[] { "NetworkingRuntime", "Editor" });
    }
}
