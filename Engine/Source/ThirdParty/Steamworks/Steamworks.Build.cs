using LuminaBuildTool.Configuration;

public class Steamworks : LuminaThirdPartyModuleRules
{
    public Steamworks(TargetInfo Target)
        : base(Target)
    {
        // Steamworks SDK 1.60, which each developer installs here because Valve's agreement keeps it out of the repository.
        BinaryType = ModuleBinaryType.HeaderOnly;

        // Included as <steam/steam_api.h>.
        PublicIncludePaths.Add("include");

        // Linux waits on the engine's 64-bit integer typedefs, which name long where Steam's name long long.
        if (Target.Platform != BuildPlatform.Windows64)
        {
            return;
        }

        PublicLibraryPaths.Add(ModulePath("lib/win64"));
        PublicSystemLibraries.Add("steam_api64");

        // A monolithic executable links every plugin, so a game that never enables Steam must start without its DLL.
        PublicDelayLoadDLLs.Add("steam_api64.dll");
        AddRuntimeDependency("lib/win64/steam_api64.dll", bOptional: true);
    }
}
