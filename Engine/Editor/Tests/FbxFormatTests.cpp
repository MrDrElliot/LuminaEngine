#include <cmath>
#include <cstring>

#include <gtest/gtest.h>

#include "SourceFormatTestUtil.h"

#include "Renderer/MeshData.h"
#include "Tools/Import/FBXImporter.h"
#include "Tools/Import/Formats/FbxFile.h"

using namespace Lumina;
using namespace Lumina::Import;
using namespace Lumina::Import::Mesh;
using namespace Lumina::TestUtil;

namespace LuminaFbxFormatTests
{
    // A skinned square under a bone that only turns, next to a leg that only moves.
    constexpr FStringView kSquare = R"(; FBX 7.4.0 project file
FBXHeaderExtension:  {
	FBXVersion: 7400
}
Definitions:  {
	ObjectType: "Model" {
		PropertyTemplate: "FbxNode" {
			Properties70:  {
				P: "Lcl Scaling", "Lcl Scaling", "", "A",1,1,1
			}
		}
	}
}
Objects:  {
	Geometry: 100, "Geometry::Shape", "Mesh" {
		Vertices: *12 {
			a: 0,0,0,2,0,0,2,0.5,0,0,0.5,0
		}
		PolygonVertexIndex: *4 {
			a: 0,1,2,-4
		}
		LayerElementNormal: 0 {
			MappingInformationType: "ByPolygon"
			ReferenceInformationType: "Direct"
			Normals: *3 {
				a: 0,0,1
			}
		}
		LayerElementUV: 0 {
			Name: "First"
			MappingInformationType: "ByPolygonVertex"
			ReferenceInformationType: "IndexToDirect"
			UV: *4 {
				a: 0,0,1,0.25
			}
			UVIndex: *4 {
				a: 0,1,1,0
			}
		}
	}
	Model: 200, "Model::Square", "Mesh" {
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",1,2.5,3
		}
	}
	Model: 300, "Model::Hip", "LimbNode" {
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,7,0
		}
	}
	Model: 301, "Model::Leg", "LimbNode" {
		Properties70:  {
			P: "Lcl Translation", "Lcl Translation", "", "A",0,-3,0
		}
	}
	Material: 350, "Material::Red Paint", "" {
		Properties70:  {
			P: "DiffuseColor", "Color", "", "A",1,0,0
		}
	}
	Deformer: 400, "Deformer::", "Skin" {
	}
	Deformer: 401, "SubDeformer::", "Cluster" {
		Indexes: *4 {
			a: 0,1,2,3
		}
		Weights: *4 {
			a: 1,1,0.5,1
		}
	}
	AnimationStack: 500, "AnimStack::Turn", "" {
		Properties70:  {
			P: "LocalStart", "KTime", "Time", "",0
			P: "LocalStop", "KTime", "Time", "",46186158000
		}
	}
	AnimationLayer: 501, "AnimLayer::Base", "" {
	}
	AnimationCurveNode: 502, "AnimCurveNode::R", "" {
	}
	AnimationCurveNode: 503, "AnimCurveNode::T", "" {
		Properties70:  {
			P: "d|X", "Number", "", "A",0
			P: "d|Y", "Number", "", "A",-3
			P: "d|Z", "Number", "", "A",0
		}
	}
	AnimationCurve: 504, "AnimCurve::", "" {
		KeyTime: *2 {
			a: 0,46186158000
		}
		KeyValueFloat: *2 {
			a: 0,90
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
	C: "OO",300,0
	C: "OO",301,300
	C: "OO",100,200
	C: "OO",350,200
	C: "OO",400,100
	C: "OO",401,400
	C: "OO",300,401
	C: "OO",501,500
	C: "OO",502,501
	C: "OO",503,501
	C: "OP",502,300, "Lcl Rotation"
	C: "OP",503,301, "Lcl Translation"
	C: "OP",504,502, "d|Z"
	C: "OP",504,503, "d|X"
}
)";

    // Writes a document the way a binary file of the given version holds it.
    class FBinaryWriter
    {
    public:

        FBinaryWriter(const FFbxDocument& InDocument, uint32 Version)
            : Document(InDocument)
            , bWide(Version >= 7500)
        {
            Bytes.Append(FStringView("Kaydara FBX Binary  \0\x1a\0", 23));
            Put(Version);
            WriteChildren(FFbxDocument::kRoot);
            WriteEnd();
        }

        FString Bytes;

    private:

        template <typename T>
        void Put(const T& Value) { Bytes.Append(FStringView(reinterpret_cast<const char*>(&Value), sizeof(T))); }

        void PutSize(int64 Size)
        {
            if (bWide)
            {
                Put(static_cast<uint64>(Size));
            }
            else
            {
                Put(static_cast<uint32>(Size));
            }
        }

        void PutText(FStringView Text)
        {
            Bytes.Append("S");
            const int32 Split = Text.Find("::");
            const FString Joined = Split == Constants::kIndexNone ? FString(Text) : FString(Text.Mid(Split + 2)) + FString(FStringView("\0\1", 2)) + FString(Text.Left(Split));
            Put(static_cast<uint32>(Joined.Len()));
            Bytes.Append(Joined);
        }

        // As a zlib stream that holds the numbers as they are, which is still a whole one.
        template <typename T>
        void PutArray(char Kind, const TVector<double>& Numbers)
        {
            FString Raw;
            for (const double Number : Numbers)
            {
                const T Value = static_cast<T>(Number);
                Raw.Append(FStringView(reinterpret_cast<const char*>(&Value), sizeof(T)));
            }
            uint32 A = 1;
            uint32 B = 0;
            for (const char Byte : Raw)
            {
                A = (A + static_cast<uint8>(Byte)) % 65521;
                B = (B + A) % 65521;
            }

            Bytes.Append(FStringView(&Kind, 1));
            Put(static_cast<uint32>(Numbers.Num()));
            Put(1u);
            Put(static_cast<uint32>(Raw.Len() + 11));
            Bytes.Append(FStringView("\x78\x01\x01", 3));
            Put(static_cast<uint16>(Raw.Len()));
            Put(static_cast<uint16>(~Raw.Len()));
            Bytes.Append(Raw);
            for (const uint32 Byte : { B >> 8, B, A >> 8, A })
            {
                Put(static_cast<uint8>(Byte));
            }
        }

        void WriteValue(int32 Node, const FFbxDocument::FValue& Value)
        {
            switch (Value.Kind)
            {
            case FFbxDocument::EValue::Integer: Bytes.Append("L"); Put(Value.Integer); break;
            case FFbxDocument::EValue::Real:    Bytes.Append("D"); Put(Value.Real); break;
            case FFbxDocument::EValue::Text:    PutText(FStringView(Value.Bytes, static_cast<int32>(Value.Size))); break;
            case FFbxDocument::EValue::Array:
                TVector<double> Numbers;
                ASSERT_TRUE(Document.Read(Node, Numbers));
                const FStringView Name = Document.Name(Node);
                if (Name == "KeyTime")
                {
                    PutArray<int64>('l', Numbers);
                }
                else if (Name.EndsWith("Index") || Name == "Indexes" || Name == "KeyAttrFlags" || Name == "KeyAttrRefCount")
                {
                    PutArray<int32>('i', Numbers);
                }
                else
                {
                    PutArray<double>('d', Numbers);
                }
                break;
            }
        }

        void WriteEnd() { Bytes.Append(FString(bWide ? 25 : 13, '\0')); }

        void WriteChildren(int32 Parent)
        {
            for (const int32 Node : Document.Children(Parent))
            {
                const int32 Width = bWide ? sizeof(uint64) : sizeof(uint32);
                const int32 At    = Bytes.Len();
                Bytes.Append(FString(Width * 3, '\0'));
                Put(static_cast<uint8>(Document.Name(Node).Len()));
                Bytes.Append(Document.Name(Node));
                const int32 FirstValue = Bytes.Len();
                for (const FFbxDocument::FValue& Value : Document.Values(Node))
                {
                    WriteValue(Node, Value);
                }
                const int64 ValueBytes = Bytes.Len() - FirstValue;
                if (!Document.ListChildren(Node).IsEmpty())
                {
                    WriteChildren(Node);
                    WriteEnd();
                }
                for (int32 i = 0; const int64 Size : { static_cast<int64>(Bytes.Len()), static_cast<int64>(Document.Values(Node).Num()), ValueBytes })
                {
                    std::memcpy(Bytes.GetData() + At + Width * i++, &Size, static_cast<size_t>(Width));
                }
            }
        }

        const FFbxDocument& Document;
        const bool          bWide;
    };

    FString ToBinary(FStringView Text, uint32 Version = 7400)
    {
        TVector<uint8> Bytes;
        Bytes.Append(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len());
        FFbxDocument Document;
        FString Reason;
        EXPECT_TRUE(Document.Parse(Move(Bytes), Reason)) << *Reason;
        return FBinaryWriter(Document, Version).Bytes;
    }

    TUniquePtr<FFbxFile> LoadFbx(FStringView Content)
    {
        FTempSource Source(".fbx", Content);
        TUniquePtr<FFbxFile> File = MakeUnique<FFbxFile>();
        FString Reason;
        EXPECT_TRUE(File->Load(Source.Path, Reason)) << *Reason;
        return File;
    }

    struct FReachableImporter : CFBXImporter
    {
        static auto Parse() { return &FReachableImporter::ParseMeshSource; }
    };

    FMeshImportData ImportFbx(FStringView Content)
    {
        FTempSource Source(".fbx", Content);
        FImportRequest Request;
        Request.SourcePath = FFixedString(Source.Path.View());
        Request.DestinationPath = "/Game/Test";
        TStrongObjectPtr<CFBXImporter> Importer = NewObject<CFBXImporter>(nullptr, FName("FbxFormatTest"), FGuid::New(), OF_Transient);
        FMeshImportData Data;
        FString Error;
        EXPECT_TRUE((Importer.Get()->*FReachableImporter::Parse())(Request, Data, Error, nullptr)) << *Error;
        return Data;
    }

    FString Mesh(FStringView Vertices, int32 VertexCount, FStringView Corners, int32 CornerCount, FStringView Settings = {})
    {
        return Format("; FBX 7.4.0 project file\nFBXHeaderExtension: {{\nFBXVersion: 7400\n}}\nGlobalSettings: {{\nProperties70: {{\n{}}}\n}}\n"
                      "Objects: {{\nGeometry: 1, \"Geometry::G\", \"Mesh\" {{\nVertices: *{} {{\na: {}\n}}\nPolygonVertexIndex: *{} {{\na: {}\n}}\n}}\n"
                      "Model: 2, \"Model::M\", \"Mesh\" {{\n}}\n}}\nConnections: {{\nC: \"OO\",2,0\nC: \"OO\",1,2\n}}\n",
                      Settings, VertexCount * 3, Vertices, CornerCount, Corners);
    }

    void ExpectSameNodes(const FFbxFile& A, const FFbxFile& B)
    {
        ASSERT_EQ(A.Nodes.Num(), B.Nodes.Num());
        for (int32 i = 0; i < A.Nodes.Num(); ++i)
        {
            ASSERT_EQ(A.Nodes[i].Name, B.Nodes[i].Name);
            ASSERT_EQ(A.Nodes[i].Parent, B.Nodes[i].Parent);
            ASSERT_EQ(A.Nodes[i].Mesh, B.Nodes[i].Mesh);
            ASSERT_EQ(A.Nodes[i].Local.Translation, B.Nodes[i].Local.Translation);
        }
    }

    TEST(FbxFile, TextAndBinaryFilesReadTheSame)
    {
        const TUniquePtr<FFbxFile> Text = LoadFbx(kSquare);
        ASSERT_EQ(Text->Nodes.Num(), 4);
        ASSERT_EQ(Text->Meshes.Num(), 1);
        EXPECT_EQ(Text->Nodes[1].Name, FStringView("Square"));
        EXPECT_EQ(Text->Nodes[1].Local.Translation, FDVector3(1.0, 2.5, 3.0));
        EXPECT_EQ(Text->Nodes[3].Name, FStringView("Leg"));
        EXPECT_EQ(Text->Nodes[3].World[3], FDVector4(0.0, 4.0, 0.0, 1.0));
        EXPECT_EQ(Text->Meshes[0].Positions[2], FDVector3(2.0, 0.5, 0.0));
        EXPECT_EQ(Text->Materials[0].Name, FStringView("Red Paint"));
        EXPECT_EQ(Text->Materials[0][FFbxFile::EMap::BaseColor].Value, FDVector3(1.0, 0.0, 0.0));

        for (const uint32 Version : { 7400u, 7500u })
        {
            const TUniquePtr<FFbxFile> Binary = LoadFbx(ToBinary(kSquare, Version));
            ExpectSameNodes(*Text, *Binary);
            ASSERT_EQ(Binary->Meshes.Num(), 1);
            const FFbxFile::FMesh& Mesh = Binary->Meshes[0];
            EXPECT_EQ(Mesh.Name, FStringView("Shape"));
            EXPECT_EQ(Mesh.Positions, Text->Meshes[0].Positions);
            EXPECT_EQ(Mesh.Corners, Text->Meshes[0].Corners);
            EXPECT_EQ(Mesh.UVs[0].Values[Mesh.UVs[0].ValueOf(2)], FDVector2(1.0, 0.25));
            EXPECT_EQ(Mesh.Normals.Values[Mesh.Normals.ValueOf(3)], FDVector3(0.0, 0.0, 1.0));
            ASSERT_EQ(Binary->Clusters.Num(), 1);
            EXPECT_EQ(Binary->Clusters[0].Bone, 2);
            EXPECT_EQ(Binary->Clusters[0].Weights, Text->Clusters[0].Weights);
            ASSERT_EQ(Binary->Clips.Num(), 1);
            EXPECT_EQ(Binary->Clips[0].Duration, 1.0);
        }
    }

    TEST(FbxFile, BigFilesReadTheSameInPieces)
    {
        FString Text("; FBX 7.4.0 project file\nFBXHeaderExtension: {\nFBXVersion: 7400\n}\nObjects: {\n");
        FString Links("Connections: {\n");
        constexpr int32 kNodes = 12000;
        for (int32 i = 1; i <= kNodes; ++i)
        {
            Text.Append(Format("Model: {}, \"Model::Node{}\", \"Null\" {{\nProperties70: {{\nP: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\",{},0.5,-{}\n}}\n}}\n", i, i, i, i));
            Links.Append(Format("C: \"OO\",{},{}\n", i, i / 3));
        }
        const FString Binary = ToBinary(Text + "}\n" + Links + "}\n");
        ASSERT_GT(Binary.Len(), 1024 * 1024);

        const TUniquePtr<FFbxFile> File = LoadFbx(Binary);
        ASSERT_EQ(File->Nodes.Num(), kNodes + 1);
        ExpectSameNodes(*LoadFbx(Text + "}\n" + Links + "}\n"), *File);
        ParseDamagedCopies<CFBXImporter>(".fbx", Binary, 100);
    }

    TEST(FbxFile, ClipsKeepWhatTheyDoNotMove)
    {
        const TUniquePtr<FFbxFile> File = LoadFbx(kSquare);
        ASSERT_EQ(File->Clips.Num(), 1);
        ASSERT_EQ(File->Clips[0].Tracks.Num(), 2);
        const FFbxFile::FTrack& Hip = File->Clips[0].Tracks[0];
        ASSERT_EQ(Hip.Node, 2);
        ASSERT_FALSE(Hip.Translation.Values.IsEmpty());
        for (const FDVector3& Value : Hip.Translation.Values)
        {
            EXPECT_EQ(Value, FDVector3(0.0, 7.0, 0.0));
        }
        EXPECT_NEAR(Hip.Rotation.Values.Last().z, std::sqrt(0.5), 1e-6);

        const FFbxFile::FTrack& Leg = File->Clips[0].Tracks[1];
        EXPECT_EQ(Leg.Translation.Values.Last(), FDVector3(90.0, -3.0, 0.0));
        for (const FDoubleQuat& Value : Leg.Rotation.Values)
        {
            EXPECT_EQ(Value, FDoubleQuat(1.0, 0.0, 0.0, 0.0));
        }
    }

    TEST(FbxFile, OldFilesNameAMeshAfterItsAttribute)
    {
        const TUniquePtr<FFbxFile> File = LoadFbx("; FBX 6.1.0 project file\nFBXHeaderExtension: {\nFBXVersion: 6100\n}\nObjects: {\n"
            "Model: \"Model::Named\", \"Mesh\" {\nVertices: 0,0,0,1,0,0,1,1,0\nPolygonVertexIndex: 0,1,-3\nNodeAttributeName: \"Geometry::Own\"\n}\n"
            "Model: \"Model::Plain\", \"Mesh\" {\nVertices: 0,0,0,1,0,0,1,1,0\nPolygonVertexIndex: 0,1,-3\n}\n}\n"
            "Connections: {\nConnect: \"OO\", \"Model::Named\", \"Model::Scene\"\nConnect: \"OO\", \"Model::Plain\", \"Model::Scene\"\n}\n");
        ASSERT_EQ(File->Meshes.Num(), 2);
        EXPECT_EQ(File->Meshes[0].Name, FStringView("Own"));
        EXPECT_EQ(File->Meshes[1].Name, FStringView("Plain"));
        EXPECT_EQ(File->Meshes[1].Corners.Num(), 3);
    }

    TEST(FbxFile, ManyCorneredFacesKeepTheirArea)
    {
        // A regular polygon, whose corners balance each other out, and an L that a fan from its first corner would cover wrongly.
        constexpr int32 kSides = 12;
        FString Circle;
        FString Corners;
        for (int32 i = 0; i < kSides; ++i)
        {
            const double Angle = 2.0 * 3.14159265358979 * i / kSides;
            Circle.Append(Format("{}{},{},0", i > 0 ? "," : "", std::cos(Angle), std::sin(Angle)));
            Corners.Append(Format("{}{}", i > 0 ? "," : "", i + 1 < kSides ? i : -kSides));
        }
        struct FCase
        {
            FString File;
            int32   Triangles;
            double  Area;
        };
        const FCase Cases[] =
        {
            { Mesh(Circle, kSides, Corners, kSides), kSides - 2, 0.5 * kSides * std::sin(2.0 * 3.14159265358979 / kSides) },
            { Mesh("2,0,0,2,1,0,1,1,0,1,2,0,0,2,0,0,0,0", 6, "0,1,2,3,4,-6", 6), 4, 3.0 },
        };
        for (const FCase& Case : Cases)
        {
            const FMeshImportData Data = ImportFbx(Case.File);
            ASSERT_EQ(Data.Resources.Num(), 1);
            const FMeshResource& Resource = *Data.Resources[0];
            ASSERT_EQ(Resource.Indices.Num(), Case.Triangles * 3);
            double Area = 0.0;
            for (int32 i = 0; i < Resource.Indices.Num(); i += 3)
            {
                const FVector3 A = Resource.Positions[Resource.Indices[i]];
                Area += Math::Length(Math::Cross(Resource.Positions[Resource.Indices[i + 1]] - A, Resource.Positions[Resource.Indices[i + 2]] - A)) * 0.5;
            }
            EXPECT_NEAR(Area, Case.Area, 1e-5);
        }
    }

    TEST(FbxFile, EveryAxisSystemEndsUpTheSameWayRound)
    {
        // The same triangle written with other axes as right, up and front, with and without a flipped sign.
        const FDVector3 Triangle[] = { FDVector3(0.0), FDVector3(0.0, 2.0, 0.0), FDVector3(0.0, 0.0, 3.0) };
        constexpr int32 kSystems[][4] = { { 0, 1, 2, 1 }, { 0, 2, 1, -1 }, { 1, 2, 0, 1 }, { 2, 1, 0, -1 }, { 1, 0, 2, -1 } };
        for (const auto& [Right, Up, Front, FrontSign] : kSystems)
        {
            FString Vertices;
            for (const FDVector3& Point : Triangle)
            {
                FDVector3 Written(0.0);
                Written[Right] = Point.x;
                Written[Up]    = Point.y;
                Written[Front] = Point.z * FrontSign;
                Vertices.Append(Format("{}{},{},{}", Vertices.IsEmpty() ? "" : ",", Written.x, Written.y, Written.z));
            }
            const FString Settings = Format("P: \"UpAxis\", \"int\", \"Integer\", \"\",{}\nP: \"UpAxisSign\", \"int\", \"Integer\", \"\",1\n"
                                            "P: \"FrontAxis\", \"int\", \"Integer\", \"\",{}\nP: \"FrontAxisSign\", \"int\", \"Integer\", \"\",{}\n"
                                            "P: \"CoordAxis\", \"int\", \"Integer\", \"\",{}\nP: \"CoordAxisSign\", \"int\", \"Integer\", \"\",1\n", Up, Front, FrontSign, Right);
            const FMeshImportData Data = ImportFbx(Mesh(Vertices, 3, "0,1,-3", 3, Settings));
            ASSERT_EQ(Data.Resources.Num(), 1);
            ASSERT_EQ(Data.MeshInstances.Num(), 1);
            for (const FVector3& Position : Data.Resources[0]->Positions)
            {
                const FVector3 Placed = FVector3(Data.MeshInstances[0].WorldTransform * FVector4(Position, 1.0f));
                EXPECT_TRUE(Algo::AnyOf(Triangle, [&](const FDVector3& Point) { return Math::Length(Placed - FVector3(Point) * 0.01f) < 1e-6f; }))
                    << Right << Up << Front << " " << Placed.x << " " << Placed.y << " " << Placed.z;
            }
        }
    }

    TEST(FbxFile, SkinsMayPointAtNothing)
    {
        FString Boneless(kSquare);
        Boneless.ReplaceInline("C: \"OO\",401,400\n", "");
        EXPECT_EQ(ImportFbx(Boneless).Skeletons.Num(), 1);

        FString OutsideTheMesh(kSquare);
        OutsideTheMesh.ReplaceInline("a: 0,1,2,3\n", "a: 0,-1,99,3\n");
        const FMeshImportData Data = ImportFbx(OutsideTheMesh);
        ASSERT_EQ(Data.Resources.Num(), 1);
        EXPECT_EQ(Data.Resources[0]->Positions.Num(), 4);
    }

    TEST(FbxFile, SaysWhatIsWrong)
    {
        const FString Binary = ToBinary(kSquare);
        for (const FString& Broken : { FString("not one"), FString(Binary.View().Left(Binary.Len() / 2)), FString() })
        {
            FTempSource Source(".fbx", Broken);
            FFbxFile File;
            FString Reason;
            EXPECT_FALSE(File.Load(Source.Path, Reason));
            EXPECT_FALSE(Reason.IsEmpty());
        }
    }

    TEST(SourceFormats, DamagedFbxFilesNeverCrashTheImport)
    {
        ParseDamagedCopies<CFBXImporter>(".fbx", kSquare, 400);
        ParseDamagedCopies<CFBXImporter>(".fbx", ToBinary(kSquare), 400);
        ParseDamagedCopies<CFBXImporter>(".fbx", ToBinary(kSquare, 7500), 400);
    }
}
