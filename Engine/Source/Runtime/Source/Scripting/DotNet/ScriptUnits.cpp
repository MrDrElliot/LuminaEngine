#include "RuntimePCH.h"
#include "ScriptUnits.h"
#include "DotNetHost.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Core/Engine/Engine.h"
#include "Core/Plugin/Plugin.h"
#include "Core/Plugin/PluginManager.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"
#include "Core/Json/Json.h"

namespace Lumina::DotNet
{
    // File name without directory or extension, which for a managed assembly is also its simple name.
    FString StemOf(FStringView Path)
    {
        const int32 Slash = Path.FindLastOf("/\\");
        const int32 Start = Slash == Constants::kIndexNone ? 0 : Slash + 1;
        const int32 Dot   = Path.FindLast('.');
        const size_t End   = (Dot == Constants::kIndexNone || Dot < Start) ? Path.Len() : Dot;
        return FString(Path.GetData() + Start, IntCastChecked<int32>(End - Start));
    }

    FString NativePath(FStringView P)
    {
        FString Result(P.GetData(), P.Len());
    #if defined(_WIN32)
        Algo::Replace(Result, '/', '\\');
    #endif
        return Result;
    }

    // Whether Path lies inside Folder, however either spells its separators.
    bool IsInFolder(FStringView Path, FStringView Folder)
    {
        if (Folder.IsEmpty() || Path.Len() <= Folder.Len())
        {
            return false;
        }
        auto IsSeparator = [](char Character) { return Character == '/' || Character == '\\'; };
        // The walk reports a folder as the disk spells it, which on Windows need not be how the unit names it.
        auto Fold = [](char Character)
        {
        #if defined(_WIN32)
            return (Character >= 'A' && Character <= 'Z') ? char(Character - 'A' + 'a') : Character;
        #else
            return Character;
        #endif
        };
        for (size_t Index = 0; Index < Folder.Len(); ++Index)
        {
            const char A = Path.GetData()[Index];
            const char B = Folder.GetData()[Index];
            if (Fold(A) != Fold(B) && !(IsSeparator(A) && IsSeparator(B)))
            {
                return false;
            }
        }
        return IsSeparator(Path.GetData()[Folder.Len()]);
    }

    // Scripts are source rather than VFS content, so a code-only plugin still gets its scripts compiled.
    template<typename TVisit>
    void ForEachScriptSource(const FString& DiskDir, FStringView ExcludedDir, TVisit&& Visit)
    {
        if (DiskDir.IsEmpty() || !Filesystem::IsDirectory(DiskDir))
        {
            return;
        }

        Filesystem::IterateDirectoryRecursive(DiskDir, [&Visit, ExcludedDir](const Filesystem::FDirectoryEntry& Entry)
        {
            if (Entry.IsDirectory() || Entry.GetExtension() != FStringView(".cs"))
            {
                return;
            }

            const FStringView P = Entry.FullPath;
            if (P.Find("/obj/") != Constants::kIndexNone || P.Find("/bin/") != Constants::kIndexNone || IsInFolder(P, ExcludedDir))
            {
                return;
            }
            Visit(P);
        });
    }

    // A package compiles optimized, into copies of its own that leave the ones an open editor loads alone. A prebuilt assembly stays where its author put it.
    void MoveCompiledAssembliesForPackaging(TVector<FScriptUnit>& Units)
    {
        for (FScriptUnit& Unit : Units)
        {
            bool bCompiled = false;
            ForEachScriptSource(Unit.DiskDir, Unit.ExcludedDir, [&bCompiled](FStringView) { bCompiled = true; });
            if (bCompiled && !Unit.IntermediateDir.IsEmpty())
            {
                Unit.AssemblyPath = Unit.IntermediateDir + "/Package/" + Unit.Name + ".dll";
            }
        }
    }

    bool HasAuthoredScripts(const FScriptUnit& Unit)
    {
        // Reflector bindings only mirror C++ types for scripts to use, so alone they are not scripts.
        bool bAuthoredSource = false;
        ForEachScriptSource(Unit.DiskDir, Unit.ExcludedDir, [&bAuthoredSource](FStringView Path)
        {
            bAuthoredSource |= !Path.EndsWith(".generated.cs");
        });
        if (bAuthoredSource)
        {
            return true;
        }
        return !Unit.AssemblyPath.IsEmpty() && Filesystem::Exists(Unit.AssemblyPath) && !Filesystem::Exists(CompiledMarkerPath(Unit.AssemblyPath));
    }

    void GatherSources(const FScriptUnit& Unit, TVector<FGatheredSource>& Out)
    {
        ForEachScriptSource(Unit.DiskDir, Unit.ExcludedDir, [&Out](FStringView P)
        {
            FGatheredSource Src;
            if (!Filesystem::ReadFile(Src.Text, P))
            {
                return;
            }

            Src.Path = FStringView(P.GetData(), P.Len());
            Out.Add(Move(Src));
        });
    }
    

    // Descriptor-declared references, resolved (restoring packages when the declaration changed).
    void ApplyScriptReferences(FScriptUnit& Unit, FStringView DescriptorPath, FStringView RootDir)
    {
        if (DescriptorPath.IsEmpty() || !Filesystem::Exists(DescriptorPath))
        {
            return;
        }
        if (!ParseScriptReferences(DescriptorPath, RootDir, Unit.Declared))
        {
            return;
        }

        const FString RestoreDir = Unit.IntermediateDir.IsEmpty()
            ? FString()
            : Unit.IntermediateDir + "/Packages";

        if (!ResolveScriptReferences(Unit.Name, RestoreDir, Unit.Declared, Unit.References, Unit.Analyzers))
        {
            LOG_ERROR("C#: unit '{}' will compile without its declared references.", Unit.Name);
        }
    }

    // The engine convention is one descriptor named for the project beside its content.
    FString FindProjectDescriptor(FStringView ProjectDir)
    {
        FString Found;
        Filesystem::IterateDirectory(ProjectDir, [&Found](const Filesystem::FDirectoryEntry& Entry)
        {
            if (Entry.IsFile() && Entry.GetExtension() == ".lproject")
            {
                Found = FStringView(Entry.FullPath.GetData(), Entry.FullPath.Len());
                return Filesystem::EVisit::Stop;
            }
            return Filesystem::EVisit::Continue;
        });
        return Found;
    }

    // The compiler assemblies LuminaSharp ships, which only code that never reaches a package may use.
    void AddToolingReferences(FScriptUnit& Unit)
    {
        const FString ManagedDir(Paths::Combine(Paths::Parent(Platform::GetCurrentProcessPath()), "DotNet/Managed"));
        for (const char* Assembly : { "Microsoft.CodeAnalysis.dll", "Microsoft.CodeAnalysis.CSharp.dll" })
        {
            FString Path = NativePath(Paths::Combine(ManagedDir, Assembly));
            if (Filesystem::Exists(Path))
            {
                Unit.Declared.Assemblies.Add(Path);
                Unit.References.Add(Move(Path));
            }
        }
    }

    // Adds Unit, then in the editor the unit its Scripts/Editor folder compiles into, which sees Unit, what Unit sees, and their editor halves.
    void AddUnitWithEditorHalf(TVector<FScriptUnit>& Units, FScriptUnit Unit, const TVector<FString>& EditorOnlyDeps)
    {
        if (Unit.DiskDir.IsEmpty())
        {
            Units.Add(Move(Unit));
            return;
        }
        Unit.ExcludedDir = Unit.DiskDir + "/" + kEditorScriptFolder;

    #if WITH_EDITOR
        FScriptUnit Editor;
        Editor.Name            = Unit.Name + kEditorUnitSuffix;
        Editor.DiskDir         = Unit.ExcludedDir;
        Editor.BinaryDir       = Unit.BinaryDir;
        Editor.IntermediateDir = Unit.IntermediateDir.IsEmpty() ? FString() : Unit.IntermediateDir + kEditorUnitSuffix;
        Editor.AssemblyPath    = Unit.BinaryDir.IsEmpty() ? FString() : Unit.BinaryDir + "/" + Editor.Name + ".dll";
        Editor.Deps            = Unit.Deps;
        for (const FString& Dep : Unit.Deps)
        {
            Editor.Deps.Add(Dep + kEditorUnitSuffix);
        }
        Editor.Deps.Add(Unit.Name);
        Editor.Deps.Append(EditorOnlyDeps);
        Editor.References      = Unit.References;
        Editor.Analyzers       = Unit.Analyzers;
        Editor.Declared        = Unit.Declared;
        Editor.bEditorOnly     = true;
        AddToolingReferences(Editor);

        Units.Add(Move(Unit));
        Units.Add(Move(Editor));
    #else
        Units.Add(Move(Unit));
    #endif
    }

    // Each unit compiles into its OWN DLL, and a disabled plugin produces no unit at all.
    TVector<FScriptUnit> BuildScriptUnits()
    {
        TVector<FScriptUnit> Units;
        TVector<FString>     PluginNames;

        // Units of EditorOnly plugins, which game scripts must not see since a package leaves them out.
        TVector<FString>     EditorPluginNames;

        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            if (Plugin == nullptr || !Plugin->IsEnabled())
            {
                continue;
            }

            FScriptUnit Unit;
            Unit.Name = FString(Plugin->GetName());
            const FString PluginDir(Plugin->GetDirectory().GetData(), Plugin->GetDirectory().Len());
            Unit.DiskDir         = Plugin->GetScriptsDirectory();
            Unit.BinaryDir       = PluginDir + "/Binaries/DotNet";
            Unit.IntermediateDir = PluginDir + "/Intermediates/DotNet/" + Unit.Name;
            Unit.AssemblyPath    = Unit.BinaryDir + "/" + Unit.Name + ".dll";
            for (const FPluginDependency& Dep : Plugin->GetDescriptor().Dependencies)
            {
                Unit.Deps.Add(Dep.Name);
            }

            ApplyScriptReferences(Unit, Plugin->GetDescriptorPath(), PluginDir);

            if (Plugin->GetDescriptor().bEditorOnly)
            {
                for (const FPluginDependency& Dep : Plugin->GetDescriptor().Dependencies)
                {
                    Unit.Deps.Add(Dep.Name + kEditorUnitSuffix);
                }
                Unit.bEditorOnly = true;
                AddToolingReferences(Unit);
                EditorPluginNames.Add(Unit.Name);
                Units.Add(Move(Unit));
                continue;
            }

            PluginNames.Add(Unit.Name);
            AddUnitWithEditorHalf(Units, Move(Unit), {});
        }

        {
            FScriptUnit Game;
            Game.Name = "Game";
            if (Global::GEngine != nullptr)
            {
                const FFixedString ScriptsDir = Global::GEngine->GetProjectScriptsDirectory();
                Game.DiskDir = FStringView(ScriptsDir.GetData(), ScriptsDir.Len());

                const FStringView ProjectPath = Global::GEngine->GetProjectPath();
                if (!ProjectPath.IsEmpty())
                {
                    const FString Root(ProjectPath.GetData(), ProjectPath.Len());
                    Game.BinaryDir       = Root + "/Binaries/DotNet";
                    Game.IntermediateDir = Root + "/Intermediates/DotNet/Game";
                    Game.AssemblyPath    = Game.BinaryDir + "/Game.dll";

                    ApplyScriptReferences(Game, FindProjectDescriptor(Root), Root);
                }
            }
            Game.Deps = PluginNames;
            AddUnitWithEditorHalf(Units, Move(Game), EditorPluginNames);
        }

        {
            FScriptUnit Engine;
            Engine.Name = kEngineScriptUnitName;
            Engine.DiskDir = Paths::GetEngineResourceDirectory() + "/Scripts";
            // Engine example scripts live next to the engine binaries (a sibling of DotNet/Managed, not in it).
            const FString ExeDir = Paths::Parent(Platform::GetCurrentProcessPath());
            Engine.BinaryDir       = NativePath(Paths::Combine(ExeDir, "DotNet"));
            Engine.IntermediateDir = NativePath(Paths::Combine(ExeDir, "DotNet/obj/Engine"));
            Engine.AssemblyPath    = Engine.BinaryDir + "/Engine.dll";
            AddUnitWithEditorHalf(Units, Move(Engine), {});
        }

        if (Global::GEngine != nullptr && Global::GEngine->IsPackaging())
        {
            MoveCompiledAssembliesForPackaging(Units);
        }
        return Units;
    }

    // A package keeps its script assemblies with LuminaSharp in the data folder's Managed directory.
    FString CookedScriptManifestPath()
    {
        return FString(Paths::Combine(Paths::GetGameDataDirectory(), "Managed/scripts.manifest.json"));
    }

    bool HasCookedScripts()
    {
        return Filesystem::Exists(CookedScriptManifestPath());
    }

    // Returns empty when no manifest is present, as in a dev run or a project with no C#.
    TVector<FScriptUnit> BuildCookedScriptUnits()
    {
        TVector<FScriptUnit> Units;

        const FString ManifestPath = CookedScriptManifestPath();
        const FString ScriptsDir = Paths::Parent(ManifestPath);

        FString Text;
        if (!Filesystem::ReadFile(Text, ManifestPath))
        {
            return Units;
        }

        FJsonValue J;
        FJsonParseError Error;
        if (!FJsonValue::Parse(Text.View(), J, &Error))
        {
            LOG_ERROR("C#: failed to parse cooked script manifest '{}': {}", ManifestPath, Error.Message);
            return Units;
        }

        const FJsonValue& Arr = J.Contains("Units") ? J["Units"] : J;
        if (!Arr.IsArray())
        {
            return Units;
        }

        for (const FJsonValue& Entry : Arr.AsArray())
        {
            if (!Entry.IsObject())
            {
                continue;
            }
            const FString Name = Entry.GetString("Name");
            if (Name.IsEmpty())
            {
                continue;
            }

            FScriptUnit Unit;
            Unit.Name = Name;
            const FString Dll = Entry.GetString("Dll", (Name + ".dll").View());
            Unit.AssemblyPath = Paths::Combine(ScriptsDir, Dll);

            for (const FJsonValue& Dep : Entry["Deps"].AsArray())
            {
                if (Dep.IsString())
                {
                    Unit.Deps.Emplace(Dep.AsString());
                }
            }

            // Staged beside the unit DLLs, so the cooked game never needs the NuGet cache.
            for (const FJsonValue& Reference : Entry["References"].AsArray())
            {
                if (Reference.IsString())
                {
                    Unit.References.Emplace(Paths::Combine(ScriptsDir, Reference.AsString()));
                }
            }
            Units.Add(Move(Unit));
        }
        return Units;
    }

    // So frequent reloads do not churn the files and the IDE does not reload projects each time.
    void WriteTextIfChanged(FStringView Path, const FString& Content)
    {
        FString Existing;
        if (Filesystem::ReadFile(Existing, Path) && Existing == Content)
        {
            return;
        }

        const TSpan<const uint8> Bytes(reinterpret_cast<const uint8*>(Content.GetData()), Content.Len());
        if (Filesystem::WriteFile(Path, Bytes))
        {
            LOG_DISPLAY("Generated C# script project: {}", Path);
        }
    }

    FString CompiledMarkerPath(const FString& DllPath)
    {
        return DllPath + ".compiled";
    }

    // The absolute path of the generated IDE project for a unit ("<DiskDir>/<Name>.Scripts.csproj").
    FString UnitProjectPath(const FScriptUnit& Unit)
    {
        return NativePath(Paths::Combine(Unit.DiskDir, Unit.Name + ".Scripts.csproj"));
    }

    // Matches the runtime cross-assembly references exactly, so IntelliSense sees the same graph.
    FString BuildCsprojXml(const FScriptUnit& Unit, const TVector<FScriptUnit>& AllUnits, const FString& LuminaSharpDll)
    {
        FString Xml;
        Xml += "<Project Sdk=\"Microsoft.NET.Sdk\">\n";
        Xml += "  <!-- GENERATED for IDE IntelliSense only (run \"dotnet.genprojects\" to refresh).\n";
        Xml += "       Scripts are compiled at runtime by the engine; this project is never the runtime\n";
        Xml += "       path and is overwritten on reload. -->\n";
        Xml += "  <PropertyGroup>\n";
        Xml += "    <TargetFramework>net10.0</TargetFramework>\n";
        Xml += "    <Nullable>enable</Nullable>\n";
        Xml += "    <ImplicitUsings>disable</ImplicitUsings>\n";
        Xml += "    <EnableDefaultItems>true</EnableDefaultItems>\n";
        // Generated reflected-type bindings read properties through raw pointers.
        Xml += "    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>\n";
        Xml += "    <AssemblyName>" + Unit.Name + "</AssemblyName>\n";
        // An IDE build produces the same artifact and nothing lands in the engine library's output.
        if (!Unit.BinaryDir.IsEmpty())
        {
            Xml += "    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>\n";
            Xml += "    <OutputPath>" + Unit.BinaryDir + "/</OutputPath>\n";
        }
        if (!Unit.IntermediateDir.IsEmpty())
        {
            Xml += "    <IntermediateOutputPath>" + Unit.IntermediateDir + "/</IntermediateOutputPath>\n";
        }
        Xml += "  </PropertyGroup>\n";
        Xml += "  <ItemGroup>\n";
        Xml += "    <Reference Include=\"LuminaSharp\">\n";
        Xml += "      <HintPath>" + LuminaSharpDll + "</HintPath>\n";
        Xml += "    </Reference>\n";
        // The generator the runtime compile loads; without it partial NativeCall bodies are missing.
        Xml += "    <Analyzer Include=\""
            + NativePath(Paths::Combine(Paths::Parent(LuminaSharpDll), "LuminaSharp.Generators.dll"))
            + "\" />\n";
        // Matches the imports ScriptCompiler adds to every runtime compile, so LoadObject<T> and bare specifiers resolve the same in the IDE.
        Xml += "    <Using Include=\"LuminaSharp.ObjectCore\" Static=\"true\" />\n";
        Xml += "    <Using Include=\"LuminaSharp.ESpecifier\" Static=\"true\" />\n";
        // The editor half has a project of its own in that folder.
        if (!Unit.ExcludedDir.IsEmpty())
        {
            Xml += "    <Compile Remove=\"" + FString(kEditorScriptFolder) + "/**\" />\n";
        }
        Xml += "  </ItemGroup>\n";

        // Named as packages rather than as their restored DLLs, so the IDE restores them the usual way.
        if (!Unit.Declared.IsEmpty())
        {
            Xml += "  <ItemGroup>\n";
            for (const FScriptPackageRef& Package : Unit.Declared.Packages)
            {
                Xml += "    <PackageReference Include=\"" + Package.Name
                    + "\" Version=\"" + Package.Version + "\" />\n";
            }
            for (const FString& Assembly : Unit.Declared.Assemblies)
            {
                const FString Stem = StemOf(Assembly);
                Xml += "    <Reference Include=\"" + Stem + "\">\n";
                Xml += "      <HintPath>" + NativePath(Assembly) + "</HintPath>\n";
                Xml += "    </Reference>\n";
            }
            for (const FString& Analyzer : Unit.Declared.Analyzers)
            {
                Xml += "    <Analyzer Include=\"" + NativePath(Analyzer) + "\" />\n";
            }
            Xml += "  </ItemGroup>\n";
        }

        FString Refs;
        for (const FString& DepName : Unit.Deps)
        {
            const FScriptUnit* Dep = nullptr;
            for (const FScriptUnit& Candidate : AllUnits)
            {
                if (Candidate.Name == DepName)
                {
                    Dep = &Candidate;
                    break;
                }
            }
            if (Dep == nullptr || Dep->DiskDir.IsEmpty() || !Filesystem::Exists(Dep->DiskDir))
            {
                continue; // the dependency ships no scripts on disk; nothing to reference
            }
            Refs += "    <ProjectReference Include=\"" + UnitProjectPath(*Dep) + "\" />\n";
        }
        if (!Refs.IsEmpty())
        {
            Xml += "  <ItemGroup>\n" + Refs + "  </ItemGroup>\n";
        }

        Xml += "</Project>\n";
        return Xml;
    }

    FString FindScriptSourceFile(FStringView TypeName)
    {
        if (TypeName.IsEmpty())
        {
            return FString();
        }

        // The stem, since a script is declared in a file named after it by every convention the templates set.
        const int32 Dot = TypeName.FindLastOf('.');
        const FStringView Short = Dot == Constants::kIndexNone ? TypeName : TypeName.Mid(Dot + 1);

        FString Wanted(Short.GetData(), Short.Len());
        Wanted += ".cs";

        FString Found;
        for (const FScriptUnit& Unit : BuildScriptUnits())
        {
            if (Unit.DiskDir.IsEmpty() || !Filesystem::Exists(Unit.DiskDir))
            {
                continue;
            }

            Filesystem::IterateDirectoryRecursive(Unit.DiskDir, [&](const Filesystem::FDirectoryEntry& Entry)
            {
                if (Entry.IsDirectory() || !Found.IsEmpty())
                {
                    return true;
                }
                if (Entry.Name.Len() == Wanted.Len()
                    && EqualsIgnoreCase(Entry.Name, FStringView(Wanted)))
                {
                    Found = FStringView(Entry.FullPath.GetData(), Entry.FullPath.Len());
                    return false;
                }
                return true;
            });

            if (!Found.IsEmpty())
            {
                break;
            }
        }

        return Found;
    }

    void GatherScriptSourceFolders(TVector<FScriptSourceFolder>& Out)
    {
        Out.Reset();

        // An editor unit holds tools rather than scripts an entity could run, so a picker never lists its files.
        TVector<FScriptUnit> Units;
        for (FScriptUnit& Unit : BuildScriptUnits())
        {
            if (!Unit.bEditorOnly && !Unit.DiskDir.IsEmpty() && Filesystem::Exists(Unit.DiskDir))
            {
                Units.Add(Move(Unit));
            }
        }

        auto ToForwardSlashes = [](FString Path)
        {
            for (char& Character : Path)
            {
                Character = Character == '\\' ? '/' : Character;
            }
            return Path;
        };

        // Collected per unit first, since the unit name only earns a folder level when more than one unit has scripts.
        TVector<TVector<FScriptSourceFolder>> PerUnit(Units.Num());
        uint32 UnitsWithScripts = 0;
        for (int32 UnitIndex = 0; UnitIndex < Units.Num(); ++UnitIndex)
        {
            const FString Root = ToForwardSlashes(Units[UnitIndex].DiskDir);
            Filesystem::IterateDirectoryRecursive(Units[UnitIndex].DiskDir, [&](const Filesystem::FDirectoryEntry& Entry)
            {
                const FStringView Name(Entry.Name);
                if (Entry.IsDirectory() || Name.Len() <= 3 || !EqualsIgnoreCase(Name.Mid(Name.Len() - 3), FStringView(".cs"))
                    || IsInFolder(Entry.FullPath, Units[UnitIndex].ExcludedDir))
                {
                    return true;
                }

                FString Relative = ToForwardSlashes(FString(Entry.FullPath.GetData(), Entry.FullPath.Len()));
                if (Relative.Len() > Root.Len() && Relative.StartsWith(Root))
                {
                    Relative.RemoveAt(0, Root.Len());
                }
                while (!Relative.IsEmpty() && Relative[0] == '/')
                {
                    Relative.RemoveAt(0, 1);
                }

                const int32 LastSlash = Relative.FindLastOf('/');
                FScriptSourceFolder& Found = PerUnit[UnitIndex].EmplaceGetRef();
                Found.Stem   = FString(Name.Mid(0, Name.Len() - 3));
                Found.Folder = LastSlash == Constants::kIndexNone ? FString() : Relative.Mid(0, LastSlash);
                Found.Path   = FString(Entry.FullPath.GetData(), Entry.FullPath.Len());
                return true;
            });
            UnitsWithScripts += PerUnit[UnitIndex].IsEmpty() ? 0u : 1u;
        }

        for (int32 UnitIndex = 0; UnitIndex < Units.Num(); ++UnitIndex)
        {
            for (FScriptSourceFolder& Found : PerUnit[UnitIndex])
            {
                if (UnitsWithScripts > 1)
                {
                    Found.Folder = Found.Folder.IsEmpty() ? Units[UnitIndex].Name : Units[UnitIndex].Name + "/" + Found.Folder;
                }
                Out.Add(Move(Found));
            }
        }
    }

    void GatherScriptSourceFiles(TVector<FString>& OutPaths)
    {
        OutPaths.Reset();

        // The same roots BuildScriptUnits compiles, minus the reference resolution that can restore packages.
        TVector<FString> Roots;
        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            if (Plugin != nullptr && Plugin->IsEnabled())
            {
                Roots.Add(Plugin->GetScriptsDirectory());
            }
        }
        if (Global::GEngine != nullptr)
        {
            const FFixedString ScriptsDir = Global::GEngine->GetProjectScriptsDirectory();
            Roots.Emplace(ScriptsDir.GetData(), ScriptsDir.Len());
        }
        Roots.Add(Paths::GetEngineResourceDirectory() + "/Scripts");

        for (const FString& Root : Roots)
        {
            ForEachScriptSource(Root, {}, [&OutPaths](FStringView P) { OutPaths.Emplace(P.GetData(), P.Len()); });
        }
    }

    void GenerateScriptProjects()
    {
        if (!IsInitialized())
        {
            return;
        }

        const FString ExePath = NativePath(Platform::GetCurrentProcessPath());
        const FString Dll = NativePath(Paths::Combine(Paths::Parent(ExePath), "DotNet/Managed/LuminaSharp.dll"));

        // The same unit graph the runtime compiles, so the IDE view matches what actually builds.
        const TVector<FScriptUnit> Units = BuildScriptUnits();
        for (const FScriptUnit& Unit : Units)
        {
            if (Unit.DiskDir.IsEmpty())
            {
                continue;
            }
            if (!Filesystem::Exists(Unit.DiskDir))
            {
                continue;
            }
            WriteTextIfChanged(UnitProjectPath(Unit), BuildCsprojXml(Unit, Units, Dll));
        }
    }
}
