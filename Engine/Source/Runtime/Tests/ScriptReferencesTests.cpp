#include <gtest/gtest.h>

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
