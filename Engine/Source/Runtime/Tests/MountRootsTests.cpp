#include <gtest/gtest.h>

#include "Core/Plugin/MountRoots.h"

using namespace Lumina;

TEST(MountRootsTests, ARootIsTheEngineResourcesTheGameOrAMountedPlugin)
{
    EXPECT_EQ(MountRoots::RootOf("/Game/Content/Props/Barrel.lasset"), "/Game");
    EXPECT_EQ(MountRoots::RootOf("/game"), "/game");
    EXPECT_EQ(MountRoots::RootOf("/Engine/Resources/Scripts"), "/Engine/Resources");
    EXPECT_TRUE(MountRoots::RootOf("/Engine/ResourcesOld/Scripts").IsEmpty());
    EXPECT_TRUE(MountRoots::RootOf("/Engine/Source").IsEmpty());
    EXPECT_TRUE(MountRoots::RootOf("/NoSuchPlugin/Scripts/Door.cs").IsEmpty());
    EXPECT_TRUE(MountRoots::RootOf("Game/Content").IsEmpty());
    EXPECT_TRUE(MountRoots::RootOf("").IsEmpty());
}

TEST(MountRootsTests, AFolderMatchOnlyCountsOnAPathBoundary)
{
    EXPECT_TRUE(MountRoots::IsInFolder("/Game/Content", MountRoots::kContent));
    EXPECT_TRUE(MountRoots::IsInFolder("/Game/content/Props", MountRoots::kContent));
    EXPECT_TRUE(MountRoots::IsInFolder("/Engine/Resources/Scripts/Core/Entity.cs", MountRoots::kScripts));
    EXPECT_FALSE(MountRoots::IsInFolder("/Game", MountRoots::kContent));
    EXPECT_FALSE(MountRoots::IsInFolder("/Game/ContentPacks/Props", MountRoots::kContent));
    EXPECT_FALSE(MountRoots::IsInFolder("/Game/Scripts/Content", MountRoots::kContent));
    EXPECT_FALSE(MountRoots::IsInFolder("/NoSuchPlugin/Scripts/Door.cs", MountRoots::kScripts));
}

TEST(MountRootsTests, ARootAndItsContentAndScriptsFoldersAreProtected)
{
    EXPECT_TRUE(MountRoots::IsProtected("/Game"));
    EXPECT_TRUE(MountRoots::IsProtected("/Game/Content"));
    EXPECT_TRUE(MountRoots::IsProtected("/Engine/Resources/Scripts"));
    EXPECT_FALSE(MountRoots::IsProtected("/Game/Shaders"));
    EXPECT_FALSE(MountRoots::IsProtected("/Game/Content/Props"));
    EXPECT_FALSE(MountRoots::IsProtected("/NoSuchPlugin"));
}

TEST(MountRootsTests, EveryRootOffersTheSameFolderLayout)
{
    const TVector<FString> Scripts = MountRoots::Folders(MountRoots::kScripts);
    ASSERT_GE(Scripts.Num(), 2);
    EXPECT_EQ(Scripts[0], "/Engine/Resources/Scripts");
    EXPECT_EQ(Scripts[1], "/Game/Scripts");
}
