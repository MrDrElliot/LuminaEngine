using LuminaBuildTool.Configuration;

public class SteamNetworkingRuntime : LuminaModuleRules
{
    public SteamNetworkingRuntime(TargetInfo Target)
        : base(Target)
    {
        BinaryType = ModuleBinaryType.SharedLibrary;
        HostType = ModuleHostType.Runtime;

        PublicIncludePaths.Add(".");

        PublicDependencyModuleNames.AddRange(new[]
        {
            "Runtime",
            "NetworkingRuntime",
        });

        PrivateDependencyModuleNames.AddRange(new[]
        {
            "RPMalloc",
            "Steamworks",
        });

        // Steam's headers stay in the files that talk to Steam, so its typedefs and macros never reach a batch.
        ExcludeFromUnity.Add("SteamPlatform.cpp");
        ExcludeFromUnity.Add("SteamNetTransport.cpp");
        ExcludeFromUnity.Add("SteamLibrary.cpp");
    }
}
