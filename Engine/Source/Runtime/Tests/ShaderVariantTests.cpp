#include <gtest/gtest.h>

#include "FileSystem/FileSystem.h"
#include "FileSystem/MemoryFileSystem.h"
#include "Renderer/ShaderCompiler.h"
#include "Renderer/ShaderPaths.h"

using namespace Lumina;

namespace
{
    constexpr FStringView kAlias = "/ShaderVariantTest";

    class ShaderVariants : public ::testing::Test
    {
    protected:
        void SetUp() override { VFS::Mount<VFS::FMemoryFileSystem>(kAlias); }
        void TearDown() override { VFS::Unmount(kAlias); }

        static FString Write(FStringView Name, FStringView Text)
        {
            const FString Path = FString(kAlias) + "/" + FString(Name);
            EXPECT_TRUE(VFS::WriteFile(Path, Text));
            return Path;
        }
    };
}

TEST_F(ShaderVariants, EachDeclaredVariantListsItsDefines)
{
    const FString Path = Write("Blur.slang", "//@variants HORIZONTAL SAMPLES=8 HORIZONTAL+SAMPLES=8\r\n[shader(\"compute\")] void Main() {}\n");
    const TVector<TVector<FString>> Expected = { { "HORIZONTAL" }, { "SAMPLES=8" }, { "HORIZONTAL", "SAMPLES=8" } };
    EXPECT_EQ(Shaders::GetVariants(Path), Expected);
}

TEST_F(ShaderVariants, AShaderWithoutTheLineHasNone)
{
    EXPECT_TRUE(Shaders::GetVariants(Write("Plain.slang", "// variants are not declared here\nvoid Main() {}\n")).IsEmpty());
    EXPECT_TRUE(Shaders::GetVariants(FString(kAlias) + "/Missing.slang").IsEmpty());
}

TEST_F(ShaderVariants, GatheringListsEveryShaderPlainAndPerVariant)
{
    Write("Blur.slang", "//@variants HORIZONTAL\nvoid Main() {}\n");
    Write("Sky.slang", "void Main() {}\n");
    Write("Notes.txt", "//@variants NOT_A_SHADER\n");

    TVector<FString> Paths;
    TVector<FShaderCompileOptions> Options;
    Shaders::GatherShaders(kAlias, Paths, Options);
    ASSERT_EQ(Paths.Num(), Options.Num());
    EXPECT_EQ(Paths.Num(), 3);
}
