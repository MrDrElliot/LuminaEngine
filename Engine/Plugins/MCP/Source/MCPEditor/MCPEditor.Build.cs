using LuminaBuildTool.Configuration;

public class MCPEditor : LuminaModuleRules
{
    public MCPEditor(TargetInfo Target)
        : base(Target)
    {
        BinaryType = ModuleBinaryType.SharedLibrary;
        HostType = ModuleHostType.Editor;

        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.AddRange(new[] { "Runtime" });

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "AgentCore",
            "Editor",
            "ImGui",
            "RPMalloc",
        });

        TestDependencyModuleNames.AddRange(new[] { "AgentCore", "Editor" });

        // The server tests register a toolset of their own, which only a reflected test suite can declare.
        bEnableTestReflection = true;
    }
}
