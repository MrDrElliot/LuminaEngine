#include "ExternalCodeEditor.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Containers/Vector.h"
#include "Log/Log.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/GenericPlatform.h"
#include "Platform/Process/PlatformProcess.h"

namespace Lumina
{
    namespace
    {
        // Resolve devenv.exe for a VS major-version range via vswhere; canonical Microsoft recipe.
        FString FindDevEnv(const char* VersionRange)
        {
            const char* VsWhereCandidates[] =
            {
                R"(C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe)",
                R"(C:\Program Files\Microsoft Visual Studio\Installer\vswhere.exe)",
            };

            for (const char* Candidate : VsWhereCandidates)
            {
                if (!Filesystem::Exists(Candidate))
                {
                    continue;
                }

                FString Args = "-latest -products * -version \"";
                Args += VersionRange;
                Args += "\" -property productPath -nologo";

                FString FirstLine;
                const int ExitCode = Platform::RunProcessAndWaitCapture(
                    UTF8_TO_TCHAR(Candidate), UTF8_TO_TCHAR(*Args), nullptr,
                    [&FirstLine](FStringView Line)
                    {
                        if (FirstLine.IsEmpty() && !Line.IsEmpty())
                        {
                            FirstLine = FStringView(Line.GetData(), Line.Len());
                        }
                    });

                if (ExitCode == 0 && !FirstLine.IsEmpty())
                {
                    return FirstLine;
                }
            }
            return FString();
        }

        FString FindVSCode()
        {
            TVector<FString> Candidates;
            const FString LocalAppData = Platform::GetEnvVariable("LOCALAPPDATA");
            if (!LocalAppData.IsEmpty())
            {
                Candidates.Emplace(LocalAppData + R"(\Programs\Microsoft VS Code\Code.exe)");
            }
            Candidates.Emplace(R"(C:\Program Files\Microsoft VS Code\Code.exe)");

            for (const FString& Candidate : Candidates)
            {
                if (Filesystem::Exists(Candidate))
                {
                    return Candidate;
                }
            }
            return FString();
        }

        FString FindRider()
        {
            // JetBrains Toolbox shim first, then classic installs (versioned folders) under Program Files.
            const FString LocalAppData = Platform::GetEnvVariable("LOCALAPPDATA");
            if (!LocalAppData.IsEmpty())
            {
                FString Toolbox = LocalAppData + R"(\Programs\Rider\bin\rider64.exe)";
                if (Filesystem::Exists(Toolbox))
                {
                    return Toolbox;
                }
            }

            FString Best;
            Filesystem::IterateDirectory(R"(C:\Program Files\JetBrains)", [&Best](const Filesystem::FDirectoryEntry& Entry)
            {
                if (!Entry.IsDirectory() || !Entry.Name.StartsWith("JetBrains Rider"))
                {
                    return;
                }

                FString Exe(Entry.FullPath.GetData(), Entry.FullPath.Len());
                Exe.Append("/bin/rider64.exe");

                if (Filesystem::Exists(Exe) && (Best.IsEmpty() || Best.CompareIgnoreCase(Exe) < 0))
                {
                    Best = Move(Exe);
                }
            });
            return Best;
        }

        enum class ECodeEditorKind : uint8
        {
            Generic,
            VisualStudio,
            VSCode,
            Rider,
        };

        // A custom path can still be one of the known editors, and each takes a line number its own way.
        ECodeEditorKind CodeEditorKindFromExe(const FString& Exe)
        {
            FString Lower = Exe;
            for (char& Char : Lower)
            {
                Char = (char)tolower((unsigned char)Char);
            }

            if (Lower.Find("devenv") != Constants::kIndexNone)
            {
                return ECodeEditorKind::VisualStudio;
            }
            if (Lower.Find("rider") != Constants::kIndexNone)
            {
                return ECodeEditorKind::Rider;
            }
            if (Lower.Find("code.exe") != Constants::kIndexNone || Lower.Find("code.cmd") != Constants::kIndexNone)
            {
                return ECodeEditorKind::VSCode;
            }
            return ECodeEditorKind::Generic;
        }

        FString MakeCodeEditorParams(ECodeEditorKind Kind, const FString& NativeFile, int32 Line)
        {
            const FString Quoted = "\"" + NativeFile + "\"";
            const FString LineText = Format("{}", Line);

            switch (Kind)
            {
            // /Edit reuses a running Visual Studio instance instead of spawning a new one.
            case ECodeEditorKind::VisualStudio:
                return Line > 0 ? FString("/Edit ") + Quoted + " /Command \"Edit.GoTo " + LineText + "\"" : FString("/Edit ") + Quoted;
            case ECodeEditorKind::VSCode:
                return Line > 0 ? FString("-r --goto \"") + NativeFile + ":" + LineText + "\"" : FString("-r ") + Quoted;
            case ECodeEditorKind::Rider:
                return Line > 0 ? FString("--line ") + LineText + " " + Quoted : Quoted;
            case ECodeEditorKind::Generic:
                break;
            }
            return Quoted;
        }

        FString FindCodeEditor(EScriptEditor Editor)
        {
            switch (Editor)
            {
            case EScriptEditor::VisualStudio2022: return FindDevEnv("[17.0,18.0)");
            case EScriptEditor::VisualStudio2026: return FindDevEnv("[18.0,19.0)");
            case EScriptEditor::VSCode:           return FindVSCode();
            case EScriptEditor::Rider:            return FindRider();
            case EScriptEditor::SystemDefault:
            case EScriptEditor::BuiltIn:          break;
            }
            return FString();
        }
    }

    FString FExternalCodeEditor::FindConfiguredEditor()
    {
        const CScriptEditorSettings* Settings = GetDefault<CScriptEditorSettings>();
        if (!Settings->CustomEditorPath.IsEmpty())
        {
            return Settings->CustomEditorPath;
        }

        // An empty result is looked for again, so an editor installed mid-session is still found.
        if (FoundExe.IsEmpty() || FoundFor != Settings->ScriptEditor)
        {
            FoundFor = Settings->ScriptEditor;
            FoundExe = FindCodeEditor(FoundFor);
        }
        return FoundExe;
    }

    void FExternalCodeEditor::Open(FStringView File, int32 Line)
    {
        const FString Exe = FindConfiguredEditor();
        FString NativeFile(File);
        if (!Exe.IsEmpty() && Filesystem::Exists(Exe))
        {
        #if defined(LE_PLATFORM_WINDOWS)
            Algo::Replace(NativeFile, '/', '\\');
        #endif

            const FString Command = "\"" + Exe + "\"";
            const FString Params = MakeCodeEditorParams(CodeEditorKindFromExe(Exe), NativeFile, Line);
            if (Platform::LaunchProcess(UTF8_TO_TCHAR(*Command), UTF8_TO_TCHAR(*Params)) == 0)
            {
                return;
            }
            LOG_WARN("Failed to launch script editor '{}'; falling back to the OS file association.", *Exe);
        }
        else if (!Exe.IsEmpty() || GetDefault<CScriptEditorSettings>()->ScriptEditor != EScriptEditor::SystemDefault)
        {
            LOG_WARN("Configured script editor was not found; falling back to the OS file association.");
        }

        Platform::LaunchURL(UTF8_TO_TCHAR(*FString(File)));
    }
}
