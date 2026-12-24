#include <cstring>

#include <gtest/gtest.h>

#include "ImportTestData.h"
#include "SourceFormatTestUtil.h"

#include "Core/Object/ObjectCore.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Tools/Import/Formats/GltfFile.h"
#include "Tools/Import/Formats/ObjFile.h"
#include "Tools/Import/GLTFImporter.h"
#include "Tools/Import/OBJImporter.h"

using namespace Lumina;
using namespace Lumina::Import;
using namespace Lumina::TestUtil;

namespace LuminaSourceFormatTests
{
    FObjFile LoadObj(FStringView Text)
    {
        FTempSource Source(".obj", Text);
        FObjFile File;
        FString Reason;
        EXPECT_TRUE(File.Load(Source.Path, Reason)) << *Reason;
        return File;
    }

    FString GltfFailure(FStringView Text)
    {
        FTempSource Source(".gltf", Text);
        FGltfFile File;
        FString Reason;
        EXPECT_FALSE(File.Load(Source.Path, Reason)) << *FString(Text);
        return Reason;
    }

    float SignedAreaZ(const FObjFile& File, const FObjFile::FSurface& Surface)
    {
        float Area = 0.0f;
        for (int32 i = 0; i + 2 < Surface.Corners.Num(); i += 3)
        {
            const FVector3 A = File.Positions[Surface.Corners[i].Position];
            const FVector3 B = File.Positions[Surface.Corners[i + 1].Position];
            const FVector3 C = File.Positions[Surface.Corners[i + 2].Position];
            Area += Math::Cross(B - A, C - A).z * 0.5f;
        }
        return Area;
    }

    TEST(ObjFile, ReadsCommentsContinuationsAndBothWaysOfCounting)
    {
        const FObjFile File = LoadObj("v 0 0 0\r\nv 1. +.5 -2.5E+1\nv 1 1 0\nvt .25 .75\n"
                                      "f 1/1 2/1 3/1 # a remark\nf -3 \\\n -2 -1\n");
        ASSERT_EQ(File.Surfaces.Num(), 1);
        ASSERT_EQ(File.Surfaces[0].Corners.Num(), 6);
        EXPECT_EQ(File.Positions[1], FVector3(1.0f, 0.5f, -25.0f));
        EXPECT_EQ(File.Surfaces[0].Corners[1].Position, 1);
        EXPECT_EQ(File.Surfaces[0].Corners[1].UV, 0);
        EXPECT_EQ(File.Surfaces[0].Corners[4].Position, 1);
        EXPECT_EQ(File.Surfaces[0].Corners[4].UV, Constants::kIndexNone);
    }

    TEST(ObjFile, DropsWhatPointsOutsideTheFile)
    {
        const FObjFile File = LoadObj("v 0 0 0\nv 1 0 0\nv 1 1 0\nvn 0 0 1\nf 1//1 2//1 3//99\nf 1 2 9\nf 0 1 2\nf -9 1 2\n");
        ASSERT_EQ(File.Surfaces.Num(), 1);
        ASSERT_EQ(File.Surfaces[0].Corners.Num(), 3);
        EXPECT_EQ(File.Surfaces[0].Corners[1].Normal, 0);
        EXPECT_EQ(File.Surfaces[0].Corners[2].Normal, Constants::kIndexNone);
    }

    TEST(ObjFile, AFileWithNothingToDrawIsAnError)
    {
        for (const FStringView Text : { FStringView(""), FStringView("v 0 0 0\nv 1 0 0\nl 1 2\n"), FStringView("v 0 0 0\nf 1 2 3\n") })
        {
            FTempSource Source(".obj", Text);
            FObjFile File;
            FString Reason;
            EXPECT_FALSE(File.Load(Source.Path, Reason));
            EXPECT_FALSE(Reason.IsEmpty());
        }
    }

    TEST(ObjFile, ConcavePolygonsKeepTheirArea)
    {
        // An L of area 3, which a fan from its first corner would cover wrongly.
        const FObjFile File = LoadObj("v 2 0 0\nv 2 1 0\nv 1 1 0\nv 1 2 0\nv 0 2 0\nv 0 0 0\nf 1 2 3 4 5 6\n");
        ASSERT_EQ(File.Surfaces.Num(), 1);
        EXPECT_EQ(File.Surfaces[0].Corners.Num(), 12);
        EXPECT_NEAR(SignedAreaZ(File, File.Surfaces[0]), 3.0f, 1e-5f);
    }

    TEST(ObjFile, ReadsMaterialsPastTheirTextureOptions)
    {
        FTempSource Library(".mtl", "newmtl Red Paint\nKd 0.5\nd 0.25\nmap_Kd -o 1 2 3 -s 2 2 2 -clamp on my tex.png\nmap_Bump -bm 0.5 n.png\n");
        const FObjFile File = LoadObj(Format("mtllib {}\nv 0 0 0\nv 1 0 0\nv 1 1 0\nusemtl Red Paint\nf 1 2 3\nusemtl Missing\nf 1 2 3\n", Library.Name));

        ASSERT_EQ(File.Materials.Num(), 1);
        EXPECT_EQ(File.Materials[0].Diffuse, FVector3(0.5f));
        EXPECT_EQ(File.Materials[0].Dissolve, 0.25f);
        EXPECT_EQ(File.Materials[0].DiffuseMap, FString("my tex.png"));
        EXPECT_EQ(File.Materials[0].BumpMap, FString("n.png"));
        ASSERT_EQ(File.Surfaces.Num(), 2);
        EXPECT_EQ(File.Surfaces[0].Material, 0);
        EXPECT_EQ(File.Surfaces[1].Material, Constants::kIndexNone);
    }

    TEST(GltfFile, ReadsGeometryAndEscapedNames)
    {
        FString Text(TestUtil::kTwoPropsGLTF);
        Text.ReplaceInline(R"("meshes":[{"name":"Prop")", R"("meshes":[{"name":"B\u00e9zier")");
        FTempSource Source(".gltf", Text);

        FGltfFile File;
        FString Reason;
        ASSERT_TRUE(File.Load(Source.Path, Reason)) << *Reason;
        ASSERT_EQ(File.Meshes().Num(), 2);
        EXPECT_EQ(File.Meshes()[0].Name, FStringView("B\xC3\xA9zier"));

        const FGltfFile::FPrimitive& Primitive = File.Meshes()[0].Primitives[0];
        FVector3 Positions[3];
        File.ReadFloats(Primitive.Find("POSITION"), &Positions[0].x, 3, 3);
        EXPECT_EQ(Positions[1], FVector3(1.0f, 0.0f, 0.0f));
        EXPECT_EQ(Positions[2], FVector3(0.0f, 2.0f, 0.0f));

        uint32 Indices[3];
        EXPECT_TRUE(File.ReadIndices(Primitive.Indices, Indices, 10, 3));
        EXPECT_EQ(Indices[2], 12u);
        EXPECT_FALSE(File.ReadIndices(Primitive.Indices, Indices, 0, 2));
    }

    TEST(GltfFile, SparseAccessorsReplaceOnlyWhatTheyName)
    {
        // Three scalars of zero, the second replaced by 1.
        FTempSource Source(".gltf", R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":8,"uri":"data:;base64,AQAAAAAAgD8="}],
            "bufferViews":[{"buffer":0,"byteLength":2},{"buffer":0,"byteOffset":4,"byteLength":4}],
            "accessors":[{"componentType":5126,"count":3,"type":"SCALAR","sparse":{"count":1,
                "indices":{"bufferView":0,"componentType":5123},"values":{"bufferView":1}}}]})");
        FGltfFile File;
        FString Reason;
        ASSERT_TRUE(File.Load(Source.Path, Reason)) << *Reason;
        float Values[3] = { 9.0f, 9.0f, 9.0f };
        File.ReadFloats(0, Values, 3, 1);
        EXPECT_EQ(Values[0], 0.0f);
        EXPECT_EQ(Values[1], 1.0f);
        EXPECT_EQ(Values[2], 0.0f);
    }

    TEST(GltfFile, PercentEscapesBecomeTheFileTheyName)
    {
        EXPECT_EQ(GltfUri::DecodePath("My%20Tex%C3%A9.png"), FString("My Tex\xC3\xA9.png"));
        EXPECT_EQ(GltfUri::DecodePath("100%.png"), FString("100%.png"));
    }

    TEST(GltfFile, SaysWhatIsWrongWithABrokenFile)
    {
        EXPECT_TRUE(GltfFailure("").View().Contains("truncated"));
        EXPECT_TRUE(GltfFailure("[]").View().Contains("not a glTF"));
        EXPECT_TRUE(GltfFailure("{\"asset\":").View().Contains("line 1"));
        EXPECT_TRUE(GltfFailure(R"({"asset":{"version":"1.0"}})").View().Contains("1.0"));
        EXPECT_TRUE(GltfFailure(R"({"extensionsRequired":["KHR_draco_mesh_compression"]})").View().Contains("Blender"));
        EXPECT_TRUE(GltfFailure(R"({"buffers":[{"byteLength":4,"uri":"nowhere.bin"}]})").View().Contains("nowhere.bin"));
        EXPECT_TRUE(GltfFailure(R"({"buffers":[{"byteLength":9,"uri":"data:;base64,AAAA"}]})").View().Contains("fewer bytes"));
        EXPECT_TRUE(GltfFailure(R"({"buffers":[{"byteLength":3,"uri":"data:;base64,AAAA"}],"bufferViews":[{"buffer":0,"byteOffset":2,"byteLength":2}]})").View().Contains("buffer view 0"));
        EXPECT_TRUE(GltfFailure(R"({"nodes":[{"children":[1]},{"children":[0]}]})").View().Contains("refers"));
        EXPECT_TRUE(GltfFailure(R"({"nodes":[{"mesh":3}]})").View().Contains("refers"));
    }

    TEST(SourceFormats, DamagedGltfFilesNeverCrashTheImport)
    {
        ParseDamagedCopies<CGLTFImporter>(".gltf", TestUtil::kTwoPropsGLTF, 1000);
    }

    TEST(SourceFormats, DamagedObjFilesNeverCrashTheImport)
    {
        ParseDamagedCopies<COBJImporter>(".obj", "o A\nv 0 0 0\nv 2 0 0\nv 2 1 0\nv 1 1 0\nv 1 2 0\nvt 0 0\nvt 1 1\nvn 0 0 1\n"
                                                 "g one\nf 1/1/1 2/2/1 3/1/1\nf 1 2 3 4 5\nusemtl X\nf -5//-1 -4//1 -3//1 -2//1\n", 1000);
    }
}
