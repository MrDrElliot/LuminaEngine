#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Cooker/AssetCooker.h"
#include "Cooker/PackageLog.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

using namespace Lumina;

TEST(AssetCookerDevelopmentOnlyFile, ProjectAndSolutionFiles)
{
    EXPECT_TRUE(IsDevelopmentOnlyGameFile("/Game/MyGame.sln"));
    EXPECT_TRUE(IsDevelopmentOnlyGameFile("/Game/MyGame.slnx"));
    EXPECT_TRUE(IsDevelopmentOnlyGameFile("/Game/MyGame.csproj"));
    EXPECT_FALSE(IsDevelopmentOnlyGameFile("/Game/Content/Level.lasset"));
    EXPECT_TRUE(IsDevelopmentOnlyGameFile("/Game/Content/Terrain/A.lterrain.modifiers"));
    EXPECT_FALSE(IsDevelopmentOnlyGameFile("/Game/Content/Terrain/A.lterrain"));
    EXPECT_TRUE(IsDevelopmentOnlyGameFile("/Game/Scripts/Player.cs"));
    EXPECT_FALSE(IsDevelopmentOnlyGameFile("/Game/UI/Hud.rml"));
}

TEST(AssetCookerStalePaks, OnlyThisPackagesUnlistedPaksGo)
{
    const FString Root = Format("{}/LuminaStalePakTests_{}", Filesystem::GetTempDirectory(), FGuid::New());
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root + "/Game-Folder.pak"));
    const uint8 Byte = 1;
    for (const char* Name : { "Game.pak", "Game-Forest.pak", "Game-Forest.pak.contents.txt", "Game-Desert.pak", "GameServer.pak", "Mod.pak", "Game.txt" })
    {
        ASSERT_TRUE(Filesystem::WriteFile(Format("{}/{}", Root, Name), TSpan<const uint8>(&Byte, 1)));
    }

    FPackageLog Log;
    RemoveStalePaks(Root, "Game", { "Game.pak", "Game-Desert.pak" }, Log);

    TVector<FString> Left;
    Filesystem::IterateDirectory(Root, [&](const Filesystem::FDirectoryEntry& Entry) { Left.Emplace(Entry.Name); });
    Algo::Sort(Left);
    EXPECT_EQ(Left, (TVector<FString>{ "Game-Desert.pak", "Game-Folder.pak", "Game.pak", "Game.txt", "GameServer.pak", "Mod.pak" }));
    EXPECT_FALSE(Log.HasErrors());
    Filesystem::RemoveTree(Root);
}
