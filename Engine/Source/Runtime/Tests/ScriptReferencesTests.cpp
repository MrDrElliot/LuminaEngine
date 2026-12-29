#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Scripting/DotNet/ScriptReferences.h"

using namespace Lumina;

TEST(ScriptReferencesTests, AMissingLocalAssemblyIsNotCachedAndIsPickedUpOnceItAppears)
{
    const FString UnitName = Format("MissingAssemblyUnit_{}", FGuid::New());
    const FString AssemblyPath = Format("{}/LuminaScriptReferencesTest_{}.dll", Filesystem::GetTempDirectory(), FGuid::New());

    DotNet::FScriptReferenceSet Declared;
    Declared.Assemblies.Add(AssemblyPath);

    TVector<FString> Analyzers;
    TVector<FString> FirstPass;
    ASSERT_TRUE(DotNet::ResolveScriptReferences(UnitName, FStringView(), Declared, FirstPass, Analyzers));
    EXPECT_TRUE(FirstPass.IsEmpty());

    ASSERT_TRUE(FileHelper::SaveStringToFile("not a real assembly, only needs to exist", AssemblyPath));

    TVector<FString> SecondPass;
    const bool bResolved = DotNet::ResolveScriptReferences(UnitName, FStringView(), Declared, SecondPass, Analyzers);
    Filesystem::RemoveFile(AssemblyPath);

    ASSERT_TRUE(bResolved);
    ASSERT_EQ(SecondPass.Num(), 1);
    EXPECT_EQ(SecondPass[0], AssemblyPath);
}

// An analyzer runs inside the compile, so handing one over as an assembly would let scripts link against it.
TEST(ScriptReferencesTests, DeclaredAnalyzersAreReadAndResolvedApartFromAssemblies)
{
    const FString Root = Format("{}/LuminaScriptAnalyzers_{}", Filesystem::GetTempDirectory(), FGuid::New());
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root));
    const FString Descriptor = Root + "/Probe.lproject";
    const FString Present = Root + "/Present.dll";
    ASSERT_TRUE(FileHelper::SaveStringToFile(R"({ "ScriptReferences": { "Assemblies": ["Linked.dll"], "Analyzers": ["Present.dll", "Absent.dll"] } })", Descriptor));
    ASSERT_TRUE(FileHelper::SaveStringToFile("only needs to exist", Present));

    DotNet::FScriptReferenceSet Declared;
    const bool bParsed = DotNet::ParseScriptReferences(Descriptor, Root, Declared);
    TVector<FString> Assemblies;
    TVector<FString> Analyzers;
    const bool bResolved = DotNet::ResolveScriptReferences(Format("AnalyzerUnit_{}", FGuid::New()), FStringView(), Declared, Assemblies, Analyzers);
    Filesystem::RemoveTree(Root);

    ASSERT_TRUE(bParsed);
    EXPECT_EQ(Declared.Assemblies.Num(), 1);
    EXPECT_EQ(Declared.Analyzers.Num(), 2);
    ASSERT_TRUE(bResolved);
    EXPECT_TRUE(Assemblies.IsEmpty());
    ASSERT_EQ(Analyzers.Num(), 1) << "a missing file is logged and left out";
    EXPECT_TRUE(Analyzers[0].EndsWith("Present.dll")) << *Analyzers[0];
}

// A package keeps a build per platform, and a game that ships the portable stub or another platform's library dies on its first call.
TEST(ScriptReferencesTests, APackageBringsTheLibrariesBuiltForThisPlatform)
{
    FString Root = Format("{}/LuminaScriptPackages_{}", Filesystem::GetTempDirectory(), FGuid::New());
    Algo::Replace(Root, '\\', '/');
    const FString Package = Root + "/cache/probe/1.0.0/";
#if defined(LE_PLATFORM_WINDOWS)
    const FString Native = "runtimes/win-x64/native/probe_native.dll";
    const FString Other  = "runtimes/linux-x64/native/libprobe_native.so";
    const FString Family = "runtimes/win/lib/net8.0/Probe.dll";
#else
    const FString Native = "runtimes/linux-x64/native/libprobe_native.so";
    const FString Other  = "runtimes/win-x64/native/probe_native.dll";
    const FString Family = "runtimes/unix/lib/net8.0/Probe.dll";
#endif
    for (const FString& File : { FString("lib/net8.0/Probe.dll"), FString("lib/net8.0/Helper.dll"), Native, Other, Family })
    {
        const FString Path = Package + File;
        ASSERT_TRUE(Filesystem::MakeDirectoryTree(Path.View().Left(Path.View().FindLast('/'))));
        ASSERT_TRUE(FileHelper::SaveStringToFile("only needs to exist", Path));
    }

    const auto RuntimeIdOf = [](const FString& File) { const FStringView Rest = File.View().Mid(9); return FString(Rest.Left(Rest.Find('/'))); };
    FString Targets;
    for (const FString& File : { Native, Other, Family })
    {
        AppendFormat(Targets, R"({}"{}": {{ "assetType": "{}", "rid": "{}" }})", Targets.IsEmpty() ? "" : ", ", File, File == Family ? "runtime" : "native", RuntimeIdOf(File));
    }
    const FString Assets = Format(R"({{ "packageFolders": {{ "{}/cache": {{}} }}, "libraries": {{ "Probe/1.0.0": {{ "path": "probe/1.0.0", "files": [] }} }},
        "targets": {{ "net10.0": {{ "Probe/1.0.0": {{ "type": "package", "runtime": {{ "lib/net8.0/Probe.dll": {{}}, "lib/net8.0/Helper.dll": {{}} }}, "runtimeTargets": {{ {} }} }} }} }} }})", Root, Targets);
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root + "/restore/obj"));
    ASSERT_TRUE(FileHelper::SaveStringToFile(Assets, Root + "/restore/obj/project.assets.json"));
    ASSERT_TRUE(FileHelper::SaveStringToFile("Probe/1.0.0;", Root + "/restore/packages.stamp"));

    DotNet::FScriptReferenceSet Declared;
    Declared.Packages.Emplace(FString("Probe"), FString("1.0.0"));
    TVector<FString> Assemblies;
    TVector<FString> Analyzers;
    const bool bResolved = DotNet::ResolveScriptReferences(Format("PackageUnit_{}", FGuid::New()), Root + "/restore", Declared, Assemblies, Analyzers);
    Filesystem::RemoveTree(Root);

    ASSERT_TRUE(bResolved);
    ASSERT_EQ(Assemblies.Num(), 3);
    EXPECT_TRUE(Algo::AnyOf(Assemblies, [&](const FString& File) { return File.EndsWith(Native); }));
    EXPECT_TRUE(Algo::AnyOf(Assemblies, [&](const FString& File) { return File.EndsWith(Family); })) << "this platform's build replaces the portable stub";
    EXPECT_TRUE(Algo::AnyOf(Assemblies, [&](const FString& File) { return File.EndsWith("Helper.dll"); }));
}
