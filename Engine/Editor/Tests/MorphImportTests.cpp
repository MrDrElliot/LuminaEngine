#include <gtest/gtest.h>

#include "SourceFormatTestUtil.h"

#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Containers/Algorithm.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/Import/FBXImporter.h"
#include "Tools/Import/GLTFImporter.h"
#include "Tools/Import/MorphImport.h"

using namespace Lumina;
using namespace Lumina::Import;
using namespace Lumina::TestUtil;

namespace LuminaMorphImportTests
{
    // A face with no bones two units up, whose Smile goes through an in-between and is played by a clip.
    constexpr FStringView kFace = R"(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXVersion: 7400
}
Objects:  {
	Geometry: 100, "Geometry::Face", "Mesh" {
		Vertices: *12 {
			a: 0,0,0,2,0,0,2,1,0,0,1,0
		}
		PolygonVertexIndex: *4 {
			a: 0,1,2,-4
		}
	}
	Geometry: 110, "Geometry::Half", "Shape" {
		Indexes: *1 {
			a: 2
		}
		Vertices: *3 {
			a: 0,0,1
		}
		Normals: *3 {
			a: 0,0,0
		}
	}
	Geometry: 111, "Geometry::Full", "Shape" {
		Indexes: *2 {
			a: 2,3
		}
		Vertices: *6 {
			a: 0,3,0,0,1,0
		}
	}
	Model: 200, "Model::Head", "Mesh" {
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,2,0
		}
	}
	Deformer: 300, "Deformer::Shapes", "BlendShape" {
	}
	Deformer: 301, "SubDeformer::Shapes.Smile", "BlendShapeChannel" {
		DeformPercent: 0
		FullWeights: *2 {
			a: 50,100
		}
	}
	AnimationStack: 500, "AnimStack::Talk", "" {
		Properties70:  {
			P: "LocalStart", "KTime", "Time", "",0
			P: "LocalStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 501, "AnimLayer::Base", "" {
	}
	AnimationCurveNode: 502, "AnimCurveNode::DeformPercent", "" {
	}
	AnimationCurve: 504, "AnimCurve::", "" {
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 0,100
		}
		KeyAttrFlags: *1 {
			a: 4
		}
		KeyAttrDataFloat: *4 {
			a: 0,0,0,0
		}
		KeyAttrRefCount: *1 {
			a: 2
		}
	}
}
Connections:  {
	C: "OO",200,0
	C: "OO",100,200
	C: "OO",300,100
	C: "OO",301,300
	C: "OO",110,301
	C: "OO",111,301
	C: "OO",501,500
	C: "OO",502,501
	C: "OP",502,301, "DeformPercent"
	C: "OP",504,502, "d|DeformPercent"
}
)";

    // One triangle with two shapes, the second named by nobody, held up by a node one unit along Y.
    constexpr FStringView kGltfFace = R"({
        "asset": { "version": "2.0" },
        "scene": 0,
        "scenes": [ { "nodes": [0] } ],
        "nodes": [ { "name": "Head", "mesh": 0, "translation": [0, 1, 0] } ],
        "buffers": [ { "byteLength": 116, "uri": "data:application/octet-stream;base64,@BYTES@" } ],
        "bufferViews": [
            { "buffer": 0, "byteOffset": 0,  "byteLength": 36 },
            { "buffer": 0, "byteOffset": 36, "byteLength": 36 },
            { "buffer": 0, "byteOffset": 72, "byteLength": 8 },
            { "buffer": 0, "byteOffset": 80, "byteLength": 16 },
            { "buffer": 0, "byteOffset": 96, "byteLength": 8 },
            { "buffer": 0, "byteOffset": 104, "byteLength": 12 } ],
        "accessors": [
            { "bufferView": 0, "count": 3, "type": "VEC3", "componentType": 5126, "min": [0,0,0], "max": [1,1,0] },
            { "bufferView": 1, "count": 3, "type": "VEC3", "componentType": 5126 },
            { "bufferView": 2, "count": 2, "type": "SCALAR", "componentType": 5126 },
            { "bufferView": 3, "count": 4, "type": "SCALAR", "componentType": 5126 } ],
        "meshes": [ {
            "name": "Face",
            "extras": { "targetNames": [ "jawOpen" ] },
            "primitives": [ { "attributes": { "POSITION": 0 }, "targets": [ { "POSITION": 1 }, { "POSITION": 0 } ] } ] } ],
        "animations": [ {
            "name": "Talk",
            "samplers": [ { "input": 2, "output": 3 } ],
            "channels": [ { "sampler": 0, "target": { "node": 0, "path": "weights" } } ] } ]
    })";

    FString Base64(TSpan<const float> Values)
    {
        constexpr const char* kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const uint8* Bytes = reinterpret_cast<const uint8*>(Values.GetData());
        const int32  Count = Values.Num() * static_cast<int32>(sizeof(float));
        FString Text;
        for (int32 i = 0; i < Count; i += 3)
        {
            const uint32 Group = (Bytes[i] << 16) | ((i + 1 < Count ? Bytes[i + 1] : 0) << 8) | (i + 2 < Count ? Bytes[i + 2] : 0);
            for (int32 Digit = 0; Digit < 4; ++Digit)
            {
                Text += Digit > Count - i ? '=' : kDigits[Group >> (18 - 6 * Digit) & 63u];
            }
        }
        return Text;
    }

    template<std::derived_from<CMeshImporter> TImporter>
    TStrongObjectPtr<TImporter> Parse(const FTempSource& Source, bool bBlendShapes = true)
    {
        FImportRequest Request;
        Request.SourcePath = FFixedString(Source.Path.View());
        Request.DestinationPath = "/Game/Face";
        TStrongObjectPtr<TImporter> Importer = NewObject<TImporter>(nullptr, FName("MorphImporter"), FGuid::New(), OF_Transient);
        Importer->bImportBlendShapes = bBlendShapes;
        FString Error;
        EXPECT_TRUE(Importer->ParseSource(Request, Error, nullptr)) << *Error;
        return Importer;
    }

    const FMeshResource* FindMesh(const Mesh::FMeshImportData& Data)
    {
        const auto Found = Algo::FindIf(Data.Resources, [](const TUniquePtr<FMeshResource>& Resource) { return Resource && Resource->GetNumVertices() > 0; });
        return Found != Data.Resources.end() ? Found->get() : nullptr;
    }

    // Where the vertices of a frame end up, whichever order they were imported in.
    bool Moves(const FMeshResource& Resource, const FMorphFrame& Frame, const FVector3& From, const FVector3& By)
    {
        return Algo::AnyOf(Frame.UnpackAll(), [&](const FMorphOffset& Offset)
        {
            return Math::Length(Resource.Positions[static_cast<int32>(Offset.Vertex)] - From) < 1.0e-3f && Math::Length(Offset.Position - By) < 1.0e-3f;
        });
    }

    TEST(MorphImport, NamesDropTheirDeformer)
    {
        EXPECT_EQ(MorphTargetName("blendShape1.Smile", 0), FName("Smile"));
        EXPECT_EQ(MorphTargetName("Smile", 0), FName("Smile"));
        EXPECT_FALSE(MorphTargetName("", 3).IsNone());
    }

    TEST(MorphImport, CurvesKeepOnlyTheKeysThatBendThem)
    {
        FAnimationResource Clip;
        const float Times[]   = { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f };
        const float Weights[] = { 0.0f, 0.25f, 0.5f, 0.75f, 0.0f };
        AddMorphCurve(Clip, "Smile", Times, Weights);
        ASSERT_EQ(Clip.Curves.Num(), 1);
        ASSERT_EQ(Clip.Curves[0].Curve.Keys.Num(), 3);
        EXPECT_FLOAT_EQ(Clip.Curves[0].Curve.Keys[1].Time, 3.0f);
        EXPECT_NEAR(Clip.Curves[0].Curve.Evaluate(1.0f), 0.25f, 1.0e-3f);

        const float Resting[] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
        AddMorphCurve(Clip, "Frown", Times, Resting);
        AddMorphCurve(Clip, "Smile", Times, Weights);
        EXPECT_EQ(Clip.Curves.Num(), 1);
    }

    TEST(MorphImport, FbxFaceWithoutBonesHangsFromItsNode)
    {
        const FTempSource Source(".fbx", kFace);
        const TStrongObjectPtr<CFBXImporter> Importer = Parse<CFBXImporter>(Source);
        const Mesh::FMeshImportData& Data = Importer->GetSourceData();

        const FMeshResource* Face = FindMesh(Data);
        ASSERT_NE(Face, nullptr);
        EXPECT_TRUE(Face->bSkinnedMesh);
        ASSERT_EQ(Data.Skeletons.Num(), 1);
        EXPECT_NE(Data.Skeletons[0]->FindBoneIndex("Head"), Constants::kIndexNone);

        ASSERT_EQ(Face->Morphs.Targets.Num(), 1);
        const FMorphTarget& Smile = Face->Morphs.Targets[0];
        EXPECT_EQ(Smile.Name, FName("Smile"));
        ASSERT_EQ(Smile.Frames.Num(), 2);
        EXPECT_FLOAT_EQ(Smile.Frames[0].Weight, 0.5f);
        EXPECT_FLOAT_EQ(Smile.Frames[1].Weight, 1.0f);
        EXPECT_EQ(Smile.Frames[0].Vertices.Num(), 1);
        EXPECT_EQ(Smile.Frames[1].Vertices.Num(), 2);

        // The file counts in centimeters, and the largest move of the full shape is three of them.
        EXPECT_NEAR(Smile.Frames[1].Scale, 0.03f, 1.0e-4f);
        EXPECT_TRUE(Algo::AllOf(Face->Positions, [](const FVector3& Position) { return Position.y > 0.019f && Position.y < 0.031f; }));
    }

    TEST(MorphImport, FbxClipPlaysTheShapeByName)
    {
        const FTempSource Source(".fbx", kFace);
        const TStrongObjectPtr<CFBXImporter> Importer = Parse<CFBXImporter>(Source);
        const Mesh::FMeshImportData& Data = Importer->GetSourceData();
        ASSERT_EQ(Data.Animations.Num(), 1);
        ASSERT_EQ(Data.Animations[0]->Curves.Num(), 1);
        EXPECT_EQ(Data.Animations[0]->Curves[0].Name, FName("Smile"));
        EXPECT_NEAR(Data.Animations[0]->Curves[0].Curve.Evaluate(0.5f), 0.5f, 1.0e-2f);
        EXPECT_NEAR(Data.Animations[0]->Duration, 1.0f, 1.0e-3f);
    }

    TEST(MorphImport, TurnedOffAFaceStaysStatic)
    {
        const FTempSource Source(".fbx", kFace);
        const TStrongObjectPtr<CFBXImporter> Importer = Parse<CFBXImporter>(Source, false);
        const FMeshResource* Face = FindMesh(Importer->GetSourceData());
        ASSERT_NE(Face, nullptr);
        EXPECT_FALSE(Face->bSkinnedMesh);
        EXPECT_TRUE(Face->Morphs.IsEmpty());
        EXPECT_TRUE(Importer->GetSourceData().Skeletons.IsEmpty());
    }

    FString GltfFace()
    {
        const float Values[] = { 0, 0, 0,  1, 0, 0,  0, 1, 0,
                                 0, 0, 0,  0.5f, 0, 0,  0, 0, 2,
                                 0, 1,
                                 0, 0,  1, 0.25f,
                                 0, 0,  0, 0, 0 };
        static_assert(sizeof(Values) == 116);
        FString Text(kGltfFace);
        Text.ReplaceInline("@BYTES@", Base64(Values));
        return Text;
    }

    TEST(MorphImport, GltfFaceReadsTargetsNamesAndWeights)
    {
        const FTempSource Source(".gltf", GltfFace());
        const TStrongObjectPtr<CGLTFImporter> Importer = Parse<CGLTFImporter>(Source);
        const Mesh::FMeshImportData& Data = Importer->GetSourceData();

        const FMeshResource* Face = FindMesh(Data);
        ASSERT_NE(Face, nullptr);
        EXPECT_TRUE(Face->bSkinnedMesh);
        ASSERT_EQ(Face->Morphs.Targets.Num(), 2);
        EXPECT_EQ(Face->Morphs.NumVertices, 3u);
        EXPECT_EQ(Face->Morphs.Targets[0].Name, FName("jawOpen"));
        EXPECT_FALSE(Face->Morphs.Targets[1].Name.IsNone());

        // The importer mirrors X, and the node holds the face one unit up.
        const FMorphFrame& Jaw = Face->Morphs.Targets[0].Frames[0];
        EXPECT_TRUE(Moves(*Face, Jaw, FVector3(-1.0f, 1.0f, 0.0f), FVector3(-0.5f, 0.0f, 0.0f)));
        EXPECT_TRUE(Moves(*Face, Jaw, FVector3(0.0f, 2.0f, 0.0f), FVector3(0.0f, 0.0f, 2.0f)));

        ASSERT_EQ(Data.Animations.Num(), 1);
        ASSERT_EQ(Data.Animations[0]->Curves.Num(), 2);
        EXPECT_EQ(Data.Animations[0]->Curves[0].Name, FName("jawOpen"));
        EXPECT_NEAR(Data.Animations[0]->Curves[0].Curve.Evaluate(1.0f), 1.0f, 1.0e-4f);
        EXPECT_NEAR(Data.Animations[0]->Curves[1].Curve.Evaluate(1.0f), 0.25f, 1.0e-4f);
        EXPECT_FLOAT_EQ(Data.Animations[0]->Duration, 1.0f);
    }

    TEST(MorphImport, DamagedFacesNeverCrash)
    {
        ParseDamagedCopies<CFBXImporter>(".fbx", kFace, 150);
        ParseDamagedCopies<CGLTFImporter>(".gltf", GltfFace(), 150);
    }
}
