#include "gtest/gtest.h"

#include <chrono>
#include <cmath>
#include <thread>

#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/MeshData.h"
#include "Tools/Import/ImportHelpers.h"
#include "World/World.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Systems/DynamicMeshCommitSystem.h"
#include "World/Entity/Systems/SystemContext.h"

using namespace Lumina;

namespace
{
    // A capped trunk, the shape a chopped tree commits, with a UV seam column like a real bark mesh.
    FDynamicMeshBuildData MakeTrunk(uint32 Sides, uint32 Rings)
    {
        FDynamicMeshBuildData Data;
        const uint32 Columns = Sides + 1;
        for (uint32 Ring = 0; Ring <= Rings; ++Ring)
        {
            const float V = (float)Ring / (float)Rings;
            for (uint32 Column = 0; Column < Columns; ++Column)
            {
                const float U = (float)Column / (float)Sides;
                const float Angle = U * 6.2831853f;
                Data.Positions.Emplace(0.5f * std::cos(Angle), V * 10.0f, 0.5f * std::sin(Angle));
                Data.UVs.Emplace(U, V * 4.0f);
            }
        }
        for (uint32 Ring = 0; Ring < Rings; ++Ring)
        {
            for (uint32 Column = 0; Column < Sides; ++Column)
            {
                const uint32 A = Ring * Columns + Column;
                const uint32 B = A + 1;
                const uint32 C = A + Columns;
                const uint32 D = C + 1;
                Data.Indices.Append({ A, C, B, B, C, D });
            }
        }
        return Data;
    }
}

// Large enough to take the chunked scan build and the parallel pack, which must still tile every triangle exactly once.
TEST(DynamicMeshCommit, ChunkedBuildCoversEveryTriangle)
{
    FDynamicMeshBuildData Data = MakeTrunk(64, 512);
    const size_t SourceTriangles = Data.Indices.Num() / 3;

    FMeshBuildOptions Options;
    Options.bGenerateTangents = true;
    TUniquePtr<FMeshResource> Resource = BuildMeshResource(Data, Options);
    Import::Mesh::GenerateMeshlets(*Resource);

    const FMeshletData& Meshlets = Resource->MeshletData;
    ASSERT_EQ(Resource->GeometrySurfaces.Num(), 1);
    const FGeometrySurface& Surface = Resource->GeometrySurfaces[0];
    EXPECT_EQ(Surface.LODMeshletOffset[0], 0u);
    EXPECT_EQ(Surface.LODMeshletCount[0], (uint32)Meshlets.Meshlets.Num());
    EXPECT_EQ(Meshlets.MeshletSpheres.Num(), Meshlets.Meshlets.Num());
    EXPECT_EQ(Meshlets.MeshletCones.Num(), Meshlets.Meshlets.Num());

    size_t Triangles   = 0;
    uint32 NextRefWord = 0;
    uint32 NextTriangle = 0;
    for (const FMeshlet& M : Meshlets.Meshlets)
    {
        EXPECT_EQ(M.VertexOffset, NextRefWord);
        EXPECT_EQ(M.TriangleOffset, NextTriangle);
        for (uint32 t = 0; t < M.TriangleCount; ++t)
        {
            const uint32 Packed = Meshlets.MeshletTriangles[M.TriangleOffset + t];
            EXPECT_LT(Packed & 0xFFu, M.VertexCount);
            EXPECT_LT((Packed >> 8) & 0xFFu, M.VertexCount);
            EXPECT_LT((Packed >> 16) & 0xFFu, M.VertexCount);
        }
        NextRefWord  += M.HasShortVertexRefs() ? (M.VertexCount + 1u) / 2u : M.VertexCount;
        NextTriangle += M.TriangleCount;
        Triangles    += M.TriangleCount;
    }
    EXPECT_EQ(Triangles, SourceTriangles);
    EXPECT_EQ(NextRefWord, static_cast<uint32>(Meshlets.MeshletVertexRefs.Num()));
    EXPECT_EQ(NextTriangle, static_cast<uint32>(Meshlets.MeshletTriangles.Num()));
}

namespace
{
    // A world with only the commit queue, whose meshes have no render layers so nothing needs a GPU.
    struct FCommitQueueWorld
    {
        CWorld*                            World  = nullptr;
        TStrongObjectPtr<CWorld>           WorldOwner;
        CDynamicMeshCommitSystem*          System = nullptr;
        TStrongObjectPtr<CDynamicMeshCommitSystem> SystemOwner;

        ECS::FRegistry& Registry() const { return World->GetEntityRegistry(); }

        FCommitQueueWorld()
        {
            RegisterPendingTypes();
            World = NewObjectUnowned<CWorld>(nullptr, FName("DynamicMeshCommitTestWorld"), FGuid::New(), OF_Transient);
            WorldOwner = World;
            Registry().Ctx().Emplace<CWorld*>(World);

            System = NewObjectUnowned<CDynamicMeshCommitSystem>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            SystemOwner = System;
            System->SetOwningWorld(World);
            System->ConfigureSystem();
            System->OnStartup(Context());
        }

        SExclusiveContext Context() const { return SExclusiveContext(SSystemContext(World)); }

        ECS::FEntity SpawnMesh(EDynamicMeshBuildProfile Profile)
        {
            const ECS::FEntity Entity = Registry().Create();
            SDynamicMeshComponent& Mesh = Registry().Emplace<SDynamicMeshComponent>(Entity);
            Mesh.RenderLayers.Bits = 0;
            Mesh.BuildProfile = Profile;
            return Entity;
        }

        SDynamicMeshComponent& Write(ECS::FEntity Entity) { return Registry().Get<ECS::Write<SDynamicMeshComponent>>(Entity); }
        const SDynamicMeshComponent& Read(ECS::FEntity Entity) { return Registry().Get<ECS::Read<SDynamicMeshComponent>>(Entity); }

        void Stage(ECS::FEntity Entity, uint32 Sides)
        {
            FDynamicMeshBuildData Data = MakeTrunk(Sides, 2);
            Write(Entity).SetBuildData(Move(Data));
        }

        // Runs the queue until Done holds, as frames would, failing after a few seconds.
        template<typename TDone>
        bool RunUntil(TDone&& Done)
        {
            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (std::chrono::steady_clock::now() < Deadline)
            {
                System->OnExclusiveUpdate(Context());
                if (Done())
                {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        }
    };
}

TEST(DynamicMeshCommitQueue, CommitPublishesOnlyWhenTheQueueRuns)
{
    FCommitQueueWorld Test;
    const ECS::FEntity Entity = Test.SpawnMesh(EDynamicMeshBuildProfile::Fast);
    Test.Stage(Entity, 8);

    ASSERT_TRUE(Test.Write(Entity).Commit());
    EXPECT_TRUE(Test.Read(Entity).IsCommitPending());
    EXPECT_EQ(Test.Read(Entity).LoadRenderData(), nullptr);

    ASSERT_TRUE(Test.RunUntil([&] { return !Test.Read(Entity).IsCommitPending(); }));
    const TSharedPtr<FDynamicMeshRenderData> Data = Test.Read(Entity).LoadRenderData();
    ASSERT_NE(Data, nullptr);
    EXPECT_EQ(Test.Read(Entity).GetTriangleCount(), 8 * 2 * 2);
}

TEST(DynamicMeshCommitQueue, CommitsBeforeTheQueueRunsBuildOnlyTheLast)
{
    FCommitQueueWorld Test;
    const ECS::FEntity Entity = Test.SpawnMesh(EDynamicMeshBuildProfile::Fast);
    const uint32 VersionBefore = Test.Read(Entity).LoadRenderDataVersion();

    Test.Stage(Entity, 8);
    ASSERT_TRUE(Test.Write(Entity).Commit());
    Test.Stage(Entity, 16);
    ASSERT_TRUE(Test.Write(Entity).Commit());

    ASSERT_TRUE(Test.RunUntil([&] { return !Test.Read(Entity).IsCommitPending(); }));
    EXPECT_EQ(Test.Read(Entity).GetTriangleCount(), 16 * 2 * 2);
    EXPECT_EQ(Test.Read(Entity).LoadRenderDataVersion(), VersionBefore + 1u);
}

TEST(DynamicMeshCommitQueue, CommitImmediatePublishesAtOnceAndDropsTheQueuedBuild)
{
    FCommitQueueWorld Test;
    const ECS::FEntity Entity = Test.SpawnMesh(EDynamicMeshBuildProfile::Fast);

    Test.Stage(Entity, 8);
    ASSERT_TRUE(Test.Write(Entity).Commit());
    Test.Stage(Entity, 16);
    ASSERT_TRUE(Test.Write(Entity).CommitImmediate());

    EXPECT_FALSE(Test.Read(Entity).IsCommitPending());
    EXPECT_EQ(Test.Read(Entity).GetTriangleCount(), 16 * 2 * 2);

    const TSharedPtr<FDynamicMeshRenderData> Immediate = Test.Read(Entity).LoadRenderData();
    Test.System->OnExclusiveUpdate(Test.Context());
    EXPECT_EQ(Test.Read(Entity).LoadRenderData(), Immediate);
}

TEST(DynamicMeshCommitQueue, SettleRebuildsAtQualityOnceTheMeshStopsChanging)
{
    FCommitQueueWorld Test;
    const ECS::FEntity Entity = Test.SpawnMesh(EDynamicMeshBuildProfile::Settle);
    Test.Stage(Entity, 8);
    ASSERT_TRUE(Test.Write(Entity).Commit());

    ASSERT_TRUE(Test.RunUntil([&] { return Test.Read(Entity).LoadRenderData() != nullptr; }));
    EXPECT_TRUE(Test.Read(Entity).LoadRenderData()->Resource->bFastMeshletBuild);

    ASSERT_TRUE(Test.RunUntil([&] { return !Test.Read(Entity).LoadRenderData()->Resource->bFastMeshletBuild; }));
    EXPECT_TRUE(Test.Read(Entity).LoadRenderData()->Resource->bLODHierarchy);
    EXPECT_EQ(Test.Read(Entity).GetTriangleCount(), 8 * 2 * 2);
}
