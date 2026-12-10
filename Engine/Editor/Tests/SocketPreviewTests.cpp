#include <gtest/gtest.h>

#include "Assets/AssetTypes/Mesh/MeshSocket.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "UI/Tools/AssetEditors/MeshEditor/SocketHierarchy.h"
#include "UI/Tools/Transactions/EditorTransaction.h"
#include "World/World.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"

using namespace Lumina;

namespace
{
    struct FSocketPreviewFixture
    {
        FSocketPreviewFixture()
        {
            STransformComponent::StaticStruct();
            SNameComponent::StaticStruct();
            RegisterPendingTypes();

            World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World);
            Mesh = NewObjectUnowned<CStaticMesh>(nullptr, FName("SocketPreviewMesh"), FGuid::New(), OF_Transient);

            Hierarchy.InitializeStatic(Mesh, &Transactions);
            Hierarchy.SetBoneWorldTransforms({ FTransform(FVector3(10.0f, 0.0f, 0.0f)).GetMatrix() });
        }

        TVector<ECS::FEntity> Previews()
        {
            TVector<ECS::FEntity> Found;
            World->GetEntityRegistry().View<SNameComponent>().ForEach([&](ECS::FEntity Entity, const SNameComponent& Name)
            {
                if (Name.Name == FName("SocketPreview"))
                {
                    Found.Add(Entity);
                }
            });
            return Found;
        }

        CWorld*             World = nullptr;
        CStaticMesh*        Mesh = nullptr;
        FTransactionManager Transactions;
        FSocketHierarchy    Hierarchy;
    };
}

TEST(SocketPreview, StaticSocketsGetUniqueNames)
{
    FSocketPreviewFixture Fixture;
    Fixture.Hierarchy.AddStaticSocket();
    Fixture.Hierarchy.AddStaticSocket();

    ASSERT_EQ(Fixture.Mesh->Sockets.Num(), 2);
    EXPECT_EQ(Fixture.Mesh->Sockets[0].SocketName, FName("Socket"));
    EXPECT_NE(Fixture.Mesh->Sockets[1].SocketName, FName("Socket"));
    EXPECT_TRUE(Fixture.Hierarchy.HasSelectedSocket());
}

TEST(SocketPreview, APreviewRidesItsSocketAndGoesWhenCleared)
{
    FSocketPreviewFixture Fixture;
    Fixture.Hierarchy.AddStaticSocket();
    const FName Socket = Fixture.Mesh->Sockets[0].SocketName;

    Fixture.Hierarchy.SetPreviewMesh(Socket, FGuid::New());
    Fixture.Hierarchy.SyncPreviews(Fixture.World);
    ASSERT_EQ(Fixture.Previews().Num(), 1);

    Fixture.Mesh->Sockets[0].RelativeTransform.SetLocation(FVector3(1.0f, 2.0f, 3.0f));
    Fixture.Hierarchy.SyncPreviews(Fixture.World);
    ASSERT_EQ(Fixture.Previews().Num(), 1);

    const FVector3 Location = Fixture.World->GetEntityTransform(Fixture.Previews()[0]).GetLocation();
    EXPECT_NEAR(Location.x, 11.0f, 1e-4f);
    EXPECT_NEAR(Location.y, 2.0f, 1e-4f);
    EXPECT_NEAR(Location.z, 3.0f, 1e-4f);

    Fixture.Hierarchy.SetPreviewMesh(Socket, FGuid::New());
    Fixture.Hierarchy.SyncPreviews(Fixture.World);
    EXPECT_EQ(Fixture.Previews().Num(), 1);

    Fixture.Hierarchy.SetPreviewMesh(Socket, FGuid());
    Fixture.Hierarchy.SyncPreviews(Fixture.World);
    EXPECT_EQ(Fixture.Previews().Num(), 0);
}

TEST(SocketPreview, APreviewGoesWithItsSocket)
{
    FSocketPreviewFixture Fixture;
    Fixture.Hierarchy.AddStaticSocket();

    Fixture.Hierarchy.SetPreviewMesh(Fixture.Mesh->Sockets[0].SocketName, FGuid::New());
    Fixture.Hierarchy.SyncPreviews(Fixture.World);
    ASSERT_EQ(Fixture.Previews().Num(), 1);

    Fixture.Mesh->Sockets.Reset();
    Fixture.Hierarchy.SyncPreviews(Fixture.World);
    EXPECT_EQ(Fixture.Previews().Num(), 0);
}
