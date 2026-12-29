#include <gtest/gtest.h>

#include "Cooker/ProjectPackager.h"

using namespace Lumina;

TEST(ProjectPackagerPlatform, ExecutableNaming)
{
    const FPackagePlatformRules Windows = FPackagePlatformRules::For(EPackagePlatform::Windows64);
    const FPackagePlatformRules Linux = FPackagePlatformRules::For(EPackagePlatform::Linux64);

    EXPECT_EQ(Windows.ExecutableFileName("MyGame"), FString("MyGame.exe"));
    EXPECT_EQ(Linux.ExecutableFileName("MyGame"), FString("MyGame"));
}

TEST(ProjectPackagerPlatform, BinariesFolder)
{
    EXPECT_EQ(FPackagePlatformRules::For(EPackagePlatform::Windows64).BinariesDirectory("C:/Engine"), FFixedString("C:/Engine/Binaries/Windows64"));
    EXPECT_EQ(FPackagePlatformRules::For(EPackagePlatform::Linux64).BinariesDirectory("/opt/Engine"), FFixedString("/opt/Engine/Binaries/Linux64"));
}

TEST(ProjectPackagerPlatform, DotNetRuntime)
{
    EXPECT_EQ(FPackagePlatformRules::For(EPackagePlatform::Windows64).DotNetRuntimeRid, FStringView("win-x64"));
    EXPECT_EQ(FPackagePlatformRules::For(EPackagePlatform::Linux64).DotNetRuntimeRid, FStringView("linux-x64"));
}
