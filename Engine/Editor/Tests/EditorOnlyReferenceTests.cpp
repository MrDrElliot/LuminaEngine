#include <gtest/gtest.h>

#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/MaterialFunction/MaterialFunction.h"
#include "Containers/Algorithm.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "FileSystem/MemoryFileSystem.h"
#include "Material/MaterialOps.h"
#include "UI/Tools/NodeGraph/Material/MaterialNodeGraph.h"
#include "UI/Tools/NodeGraph/Material/Nodes/MaterialNode_Function.h"

using namespace Lumina;

namespace
{
    constexpr const char* kAlias = "/EditorOnlyReferenceTests";
}

// A material function only a graph node calls is editor state, so a game build neither loads it with the material nor ships it.
TEST(EditorOnlyReferences, AFunctionOnlyAGraphNodeCallsIsSavedAsEditorOnly)
{
    RegisterPendingTypes();
    VFS::Unmount(kAlias);
    VFS::Mount<VFS::FMemoryFileSystem>(kAlias);

    const FString FunctionPath = Format("{}/MF_Shared", kAlias);
    const FString MaterialPath = Format("{}/M_Calls", kAlias);
    TStrongObjectPtr<CMaterialFunction> Function = NewObject<CMaterialFunction>(CPackage::CreatePackage(FunctionPath), FName("MF_Shared"));
    TStrongObjectPtr<CMaterial> Material = NewObject<CMaterial>(CPackage::CreatePackage(MaterialPath), FName("M_Calls"));

    CMaterialNodeGraph* Graph = MaterialOps::FindOrCreateGraph(Material.Get());
    ASSERT_NE(Graph, nullptr);
    // Node classes are not exported from the editor module, so the class comes by name as an agent gets it.
    CClass* CallClass = MaterialOps::ResolveNodeType("CMaterialExpression_MaterialFunctionCall");
    ASSERT_NE(CallClass, nullptr);
    CEdGraphNode* Call = Graph->CreateNode(CallClass);
    ASSERT_NE(Call, nullptr);
    static_cast<CMaterialExpression_MaterialFunctionCall*>(Call)->Function = Function.Get();

    ASSERT_TRUE(CPackage::SavePackage(Material->GetPackage(), MaterialPath));

    const TVector<FObjectImport>& Imports = Material->GetPackage()->ImportTable;
    const auto Found = Algo::FindIf(Imports, [&](const FObjectImport& Import) { return Import.ObjectGUID == Function->GetGUID(); });
    ASSERT_NE(Found, Imports.end()) << "the editor still needs the reference to rebuild the graph";
    EXPECT_EQ(Found->Type, EDependencyType::EditorOnly);
    EXPECT_TRUE(LoadsWithReferrer(Found->Type)) << "the editor loads it alongside, so the node finds its function";

    VFS::Unmount(kAlias);
}
