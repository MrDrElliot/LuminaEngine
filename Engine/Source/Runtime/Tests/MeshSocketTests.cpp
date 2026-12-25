#include <gtest/gtest.h>

#include "Assets/AssetTypes/Animation/Montage/AnimationMontage.h"
#include "Assets/AssetTypes/Mesh/MeshSocket.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/ObjectCore.h"
#include "World/Entity/Components/AnimationGraphComponent.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/AnimationSubsystem.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    SMeshSocket MakeSocket(const char* Name, const char* Bone, float OffsetX)
    {
        SMeshSocket Socket;
        Socket.SocketName = FName(Name);
        Socket.BoneName = FName(Bone);
        Socket.RelativeTransform = FTransform(FVector3(OffsetX, 0.0f, 0.0f));
        return Socket;
    }

    struct FSocketRig
    {
        CSkeleton*     Skeleton = nullptr;
        CSkeletalMesh* Mesh = nullptr;
    };

    // The skeleton carries Grip and Back, and the mesh overrides Back and adds Muzzle.
    FSocketRig MakeSocketRig()
    {
        FSocketRig Rig;
        Rig.Skeleton = NewObjectUnowned<CSkeleton>();
        Rig.Skeleton->Sockets.Add(MakeSocket("Grip", "Hand", 1.0f));
        Rig.Skeleton->Sockets.Add(MakeSocket("Back", "Spine", 2.0f));

        Rig.Mesh = NewObjectUnowned<CSkeletalMesh>();
        Rig.Mesh->Skeleton = Rig.Skeleton;
        Rig.Mesh->Sockets.Add(MakeSocket("Back", "Chest", 3.0f));
        Rig.Mesh->Sockets.Add(MakeSocket("Muzzle", "Hand", 4.0f));
        return Rig;
    }
}

TEST(MeshSocket, MeshSocketOverridesTheSkeletonSocketOfTheSameName)
{
    const FSocketRig Rig = MakeSocketRig();

    const SMeshSocket* Back = Rig.Mesh->FindSocket(FName("Back"));
    ASSERT_NE(Back, nullptr);
    EXPECT_EQ(Back->BoneName, FName("Chest"));
    EXPECT_FLOAT_EQ(Back->RelativeTransform.GetLocation().x, 3.0f);

    const SMeshSocket* Grip = Rig.Mesh->FindSocket(FName("Grip"));
    ASSERT_NE(Grip, nullptr);
    EXPECT_EQ(Grip->BoneName, FName("Hand"));

    EXPECT_NE(Rig.Mesh->FindSocket(FName("Muzzle")), nullptr);
    EXPECT_EQ(Rig.Mesh->FindSocket(FName("Missing")), nullptr);

    // The skeleton itself never sees the mesh's sockets.
    EXPECT_EQ(Rig.Skeleton->FindSocket(FName("Back"))->BoneName, FName("Spine"));
    EXPECT_EQ(Rig.Skeleton->FindSocket(FName("Muzzle")), nullptr);
}

TEST(MeshSocket, ActiveSocketsListTheMeshFirstAndDropShadowedSkeletonSockets)
{
    const FSocketRig Rig = MakeSocketRig();

    TVector<const SMeshSocket*> Active;
    Rig.Mesh->CollectActiveSockets(Active);

    ASSERT_EQ(Active.Num(), 3);
    EXPECT_EQ(Active[0]->SocketName, FName("Back"));
    EXPECT_EQ(Active[0]->BoneName, FName("Chest"));
    EXPECT_EQ(Active[1]->SocketName, FName("Muzzle"));
    EXPECT_EQ(Active[2]->SocketName, FName("Grip"));
}

TEST(MeshSocket, MeshWithoutSkeletonResolvesOnlyItsOwnSockets)
{
    TStrongObjectPtr<CSkeletalMesh> Mesh = NewObject<CSkeletalMesh>();
    Mesh->Sockets.Add(MakeSocket("Muzzle", "Hand", 1.0f));

    EXPECT_NE(Mesh->FindSocket(FName("Muzzle")), nullptr);
    EXPECT_EQ(Mesh->FindSocket(FName("Grip")), nullptr);

    TVector<const SMeshSocket*> Active;
    Mesh->CollectActiveSockets(Active);
    EXPECT_EQ(Active.Num(), 1);
}

namespace
{
    CWorld* MakeSocketWorld()
    {
        RegisterPendingTypes();
        return NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    }

    TUniquePtr<FSkeletonResource> MakeArmBones()
    {
        TUniquePtr<FSkeletonResource> Bones = MakeUnique<FSkeletonResource>();
        for (const char* Name : { "Spine", "Hand" })
        {
            FSkeletonResource::FBoneInfo Bone;
            Bone.Name           = FName(Name);
            Bone.ParentIndex    = Bones->Bones.Num() - 1;
            Bone.InvBindMatrix  = FMatrix4::Identity();
            Bone.LocalTransform = FMatrix4::Identity();
            Bones->BoneNameToIndex[Bone.Name] = Bones->Bones.Num();
            Bones->Bones.Add(Bone);
        }
        Bones->BuildBindPoseCache();
        return Bones;
    }
}

TEST(MeshSocket, TheSubsystemListsAnEntitysSocketsAndBones)
{
    CWorld* World = MakeSocketWorld();
    CAnimationSubsystem& Animation = *World->GetAnimation();
    const FSocketRig Rig = MakeSocketRig();
    Rig.Skeleton->SetSkeletonResource(MakeArmBones());

    const ECS::FEntity Entity = World->GetEntityRegistry().Create();
    World->GetEntityRegistry().Emplace<SSkeletalMeshComponent>(Entity).SkeletalMesh = Rig.Mesh;

    TVector<FName> Sockets;
    Animation.GetSocketNames(Entity, Sockets);
    ASSERT_EQ(Sockets.Num(), 3);
    EXPECT_EQ(Sockets[2], FName("Grip"));

    TVector<FName> Bones;
    Animation.GetBoneNames(Entity, Bones);
    ASSERT_EQ(Bones.Num(), 2);
    EXPECT_EQ(Animation.GetBoneIndex(Entity, Bones[1]), 1);
    EXPECT_EQ(Animation.GetBoneName(Entity, 1), FName("Hand"));
    EXPECT_EQ(Animation.GetBoneName(Entity, 2), FName());
    EXPECT_EQ(Animation.GetParentBone(Entity, "Hand"), FName("Spine"));
    EXPECT_EQ(Animation.GetParentBone(Entity, "Spine"), FName()) << "the root has no parent";
    EXPECT_EQ(Animation.GetParentBone(Entity, "Missing"), FName());

    Animation.GetSocketNames(ECS::NullEntity, Sockets);
    Animation.GetBoneNames(ECS::NullEntity, Bones);
    EXPECT_TRUE(Sockets.IsEmpty());
    EXPECT_TRUE(Bones.IsEmpty());
}

TEST(MeshSocket, TheSubsystemPlacesAStaticMeshSocketInTheWorld)
{
    CWorld* World = MakeSocketWorld();
    CAnimationSubsystem& Animation = *World->GetAnimation();
    CStaticMesh* Mesh = NewObjectUnowned<CStaticMesh>();
    Mesh->Sockets.Add(MakeSocket("Tip", "", 1.0f));

    const ECS::FEntity Entity = World->GetEntityRegistry().Create();
    World->GetEntityRegistry().Emplace<STransformComponent>(Entity).SetLocation(FVector3(5.0f, 0.0f, 0.0f));
    World->GetEntityRegistry().Emplace<SStaticMeshComponent>(Entity).StaticMesh = Mesh;

    TVector<FName> Sockets;
    Animation.GetSocketNames(Entity, Sockets);
    ASSERT_EQ(Sockets.Num(), 1);
    EXPECT_EQ(Sockets[0], FName("Tip"));
    EXPECT_NEAR(Animation.GetSocketTransform(Entity, "Tip").GetLocation().x, 6.0f, 1e-4f);
    EXPECT_EQ(Animation.GetSocketTransform(Entity, "Missing").GetLocation(), FVector3(0.0f));
}

// A destroyed entity's slot goes to the next spawn, which must not find an animation waiting there.
TEST(MeshSocket, PlayingOnADestroyedEntityAddsNothing)
{
    CWorld* World = MakeSocketWorld();
    CAnimationSubsystem& Animation = *World->GetAnimation();
    CAnimationMontage* Montage = NewObjectUnowned<CAnimationMontage>();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    const ECS::FEntity Gone = Registry.Create();
    Registry.Destroy(Gone);

    for (const ECS::FEntity Entity : { Gone, ECS::NullEntity })
    {
        Animation.Play(Entity, nullptr);
        EXPECT_EQ(Animation.PlayMontage(Entity, Montage), 0u);
    }

    const ECS::FEntity Next = Registry.Create();
    EXPECT_FALSE(Registry.HasAll<SSimpleAnimationComponent>(Next));
    EXPECT_FALSE(Registry.HasAll<SAnimationGraphComponent>(Next));
}
