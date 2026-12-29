#include <gtest/gtest.h>

#include "AssetRegistryTestAccess.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetRegistry/CookRoot.h"
#include "Assets/AssetTypes/DataTable/DataTable.h"
#include "Cooker/Graph/CookGraph.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"

using namespace Lumina;

namespace
{
    FAssetDataPtr CreateAsset(FAssetRegistry& Registry, const char* Path, const char* Name)
    {
        CDataTable* Table = NewObjectUnowned<CDataTable>(CPackage::CreatePackage(Path), Name);
        Registry.AssetCreated(Table);
        return Registry.GetAssetByGUID(Table->GetGUID());
    }

    void SetDependency(FAssetRegistry& Registry, const FAssetDataPtr& From, const FAssetDataPtr& To, EDependencyType Type)
    {
        FAssetData Edited = *From;
        Edited.Dependencies = { { To->AssetGUID, Type } };
        FAssetRegistryTestAccess::ReplaceEntry(Registry, Move(Edited));
    }

    void ExpectOwnedEdgePullsSubtree(bool bHardRootFirst)
    {
        CDataTable::StaticClass();
        RegisterPendingTypes();

        FAssetRegistry& Registry = FAssetRegistry::Get();
        const FString Base = FString("/CookGraphRechunk") + (bHardRootFirst ? "HardFirst" : "OwnedFirst");

        FAssetDataPtr A = CreateAsset(Registry, *(Base + "/A/A"), "A");
        FAssetDataPtr P = CreateAsset(Registry, *(Base + "/P/P"), "P");
        FAssetDataPtr B = CreateAsset(Registry, *(Base + "/Shared/B"), "B");
        FAssetDataPtr C = CreateAsset(Registry, *(Base + "/Shared/C"), "C");
        ASSERT_TRUE(A && P && B && C);

        SetDependency(Registry, A, B, EDependencyType::Hard);
        SetDependency(Registry, P, B, EDependencyType::Owned);
        SetDependency(Registry, B, C, EDependencyType::Hard);

        const FName Main("Main");
        const FName Owner("Owner");
        FCookGraph Graph(Registry);
        if (bHardRootFirst)
        {
            Graph.AddFolderRoot(*(Base + "/A"), Main);
            Graph.Traverse();
            Graph.AddFolderRoot(*(Base + "/P"), Owner);
        }
        else
        {
            Graph.AddFolderRoot(*(Base + "/P"), Owner);
            Graph.Traverse();
            Graph.AddFolderRoot(*(Base + "/A"), Main);
        }
        Graph.Traverse();

        for (const FCookGraphIssue& Issue : Graph.GetIssues())
        {
            ADD_FAILURE() << *Issue.Source << ": " << *Issue.Detail;
        }
        EXPECT_EQ(Graph.GetChunkFor(A->AssetGUID), Main);
        EXPECT_EQ(Graph.GetChunkFor(P->AssetGUID), Owner);
        EXPECT_EQ(Graph.GetChunkFor(B->AssetGUID), Owner);
        EXPECT_EQ(Graph.GetChunkFor(C->AssetGUID), Owner);

        int32 OwnedNodes = 0;
        for (const FCookNode* Node : Graph.GetReachableNodesSorted())
        {
            if (Node->AssetGUID == B->AssetGUID || Node->AssetGUID == C->AssetGUID)
            {
                EXPECT_EQ(Node->Chunk, Owner);
                ++OwnedNodes;
            }
        }
        EXPECT_EQ(OwnedNodes, 2);

        for (const FGuid& Guid : { A->AssetGUID, P->AssetGUID, B->AssetGUID, C->AssetGUID })
        {
            Registry.AssetDeleted(Guid);
        }
    }
}

TEST(CookGraph, OwnedEdgeToReachedNodeMovesItsSubtree)
{
    ExpectOwnedEdgePullsSubtree(true);
}

TEST(CookGraph, OwnedEdgeBeforeHardRootKeepsItsSubtree)
{
    ExpectOwnedEdgePullsSubtree(false);
}

namespace LuminaCookGraphPackTests
{
    // Four assets under one folder, listed for as long as a test runs.
    struct FCookGraphAssets
    {
        explicit FCookGraphAssets(const char* InBase)
            : Base(InBase)
        {
            CDataTable::StaticClass();
            RegisterPendingTypes();
            for (const char* Name : { "Game/Map", "Shared/Rock", "Winter/Map", "Winter/Snow" })
            {
                Assets.Add(CreateAsset(Registry, *(Base + "/" + Name), VFS::FileName(Name).GetData()));
            }
        }

        ~FCookGraphAssets()
        {
            for (const FAssetDataPtr& Asset : Assets)
            {
                Registry.AssetDeleted(Asset->AssetGUID);
            }
        }

        FName ChunkOf(const FCookGraph& Graph, int32 Index) const { return Graph.GetChunkFor(Assets[Index]->AssetGUID); }

        // The whole folder ships with the game, except for the pack inside it.
        TVector<FCookRoot> Roots() const { return { { Base + "/", FName("Main") }, { Base + "/Winter/", FName("Winter"), true } }; }

        FAssetRegistry&        Registry = FAssetRegistry::Get();
        FString                Base;
        TVector<FAssetDataPtr> Assets;
    };

    enum { GameMap, Rock, WinterMap, Snow };

TEST(CookGraphPacks, APackTakesItsFolderAndWhatOnlyItUses)
{
    FCookGraphAssets Assets("/CookGraphPackOwn");
    SetDependency(Assets.Registry, Assets.Assets[WinterMap], Assets.Assets[Rock], EDependencyType::Hard);

    FCookGraph Graph(Assets.Registry);
    Graph.AddRoots({ { Assets.Base + "/Game/Map", FName("Main") }, { Assets.Base + "/Winter/", FName("Winter"), true } });
    Graph.Traverse();
    EXPECT_TRUE(Graph.GetIssues().IsEmpty());
    EXPECT_TRUE(Graph.IsPack("Winter"));
    EXPECT_EQ(Assets.ChunkOf(Graph, GameMap), FName("Main"));
    EXPECT_EQ(Assets.ChunkOf(Graph, WinterMap), FName("Winter"));
    EXPECT_EQ(Assets.ChunkOf(Graph, Rock), FName("Winter"));

    FCookGraph Whole(Assets.Registry);
    Whole.AddRoots(Assets.Roots());
    Whole.Traverse();
    EXPECT_EQ(Assets.ChunkOf(Whole, Snow), FName("Winter")) << "a folder the game ships whole leaves out the pack inside it";
    EXPECT_EQ(Assets.ChunkOf(Whole, Rock), FName("Main"));
}

TEST(CookGraphPacks, WhatTheGameAlsoUsesShipsWithTheGame)
{
    FCookGraphAssets Assets("/CookGraphPackShared");
    SetDependency(Assets.Registry, Assets.Assets[GameMap], Assets.Assets[Rock], EDependencyType::Soft);
    SetDependency(Assets.Registry, Assets.Assets[WinterMap], Assets.Assets[Rock], EDependencyType::Hard);

    FCookGraph Graph(Assets.Registry);
    Graph.AddRoots({ { Assets.Base + "/Game/Map", FName("Main") }, { Assets.Base + "/Winter/", FName("Winter"), true } });
    Graph.Traverse();
    EXPECT_EQ(Assets.ChunkOf(Graph, Rock), FName("Main"));
    EXPECT_EQ(Assets.ChunkOf(Graph, WinterMap), FName("Winter"));
    EXPECT_TRUE(Graph.GetIssues().IsEmpty());
}

TEST(CookGraphPacks, TheGamePointsIntoAPackSoftlyAndANeedIsReported)
{
    FCookGraphAssets Assets("/CookGraphPackLink");
    SetDependency(Assets.Registry, Assets.Assets[GameMap], Assets.Assets[WinterMap], EDependencyType::Soft);
    FCookGraph Soft(Assets.Registry);
    Soft.AddRoots(Assets.Roots());
    Soft.Traverse();
    EXPECT_EQ(Assets.ChunkOf(Soft, WinterMap), FName("Winter"));
    EXPECT_TRUE(Soft.GetIssues().IsEmpty());

    SetDependency(Assets.Registry, Assets.Assets[WinterMap], Assets.Assets[Snow], EDependencyType::Hard);
    SetDependency(Assets.Registry, Assets.Assets[GameMap], Assets.Assets[WinterMap], EDependencyType::Hard);
    FCookGraph Hard(Assets.Registry);
    Hard.AddRoots(Assets.Roots());
    Hard.Traverse();
    EXPECT_EQ(Assets.ChunkOf(Hard, WinterMap), FName("Main"));
    EXPECT_EQ(Assets.ChunkOf(Hard, Snow), FName("Main")) << "what it needs has to come along";
    EXPECT_EQ(Hard.GetIssues().Num(), 2);
}
}
