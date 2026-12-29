#include <cstring>

#include <gtest/gtest.h>

#include "ImportTestData.h"
#include "ScopedTempMountTestUtil.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/Factories/Factory.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Threading/Thread.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Renderer/SkeletonResource.h"
#include "Renderer/SkinnedSurface.h"
#include "TaskSystem/ThreadedCallback.h"
#include "Tools/Import/GLTFImporter.h"
#include "Tools/Import/ImportPipeline.h"
#include "Tools/Import/ImportPreset.h"
#include "Tools/Import/ImportProcessor.h"

using namespace Lumina;

namespace LuminaImportPipelineTests
{
    using TestUtil::kTwoPropsGLTF;

    struct FImportFixture
    {
        TestUtil::FScopedTempMount Mount{ "/Game", "LuminaImportPipelineTests" };
        FString SourcePath = Format("{}/TwoProps_{}.gltf", Filesystem::GetTempDirectory(), FGuid::New().ToString());
        FFixedString Destination = "/Game/TwoProps";
        bool bReplaceExisting = false;
        TVector<TStrongObjectPtr<CObject>> Created;

        FImportFixture()
        {
            WriteSource(kTwoPropsGLTF);
        }

        ~FImportFixture()
        {
            for (const TStrongObjectPtr<CObject>& Object : Created)
            {
                if (Object.IsValid())
                {
                    FAssetRegistry::Get().AssetDeleted(Object->GetGUID());
                    CFactory::DiscardNew(Object.Get());
                }
            }
            Filesystem::RemoveFile(Source());
        }

        FStringView Source() const { return FStringView(*SourcePath, SourcePath.Len()); }

        void WriteSource(const char* Text) const
        {
            const TSpan64<const uint8> Bytes(reinterpret_cast<const uint8*>(Text), static_cast<int64>(strlen(Text)));
            ASSERT_TRUE(Filesystem::WriteFile(Source(), Bytes));
        }

        FImportRequest Request() const
        {
            return FImportRequest{ FFixedString(*SourcePath, SourcePath.Len()), Destination, bReplaceExisting };
        }

        // Every mesh the import made, in creation order.
        TVector<CMesh*> Import(const ImportPipeline::FImportSetup& Setup, CImporter** OutImporter = nullptr)
        {
            FString Error;
            CImporter* Importer = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Request(), Setup, Error);
            EXPECT_NE(Importer, nullptr) << *Error;
            if (Importer == nullptr)
            {
                return {};
            }
            if (OutImporter != nullptr)
            {
                *OutImporter = Importer;
            }

            FImportResult Result;
            EXPECT_TRUE(Importer->ParseSource(Request(), Error, nullptr)) << *Error;
            Importer->Build(Request(), Result, nullptr);
            EXPECT_TRUE(Result.Succeeded()) << *Result.Error;

            TVector<CMesh*> Meshes;
            for (const TStrongObjectPtr<CObject>& Object : Result.CreatedObjects)
            {
                Created.Add(Object);
                if (CMesh* Mesh = Cast<CMesh>(Object.Get()))
                {
                    Meshes.Add(Mesh);
                }
            }
            if (OutImporter == nullptr)
            {
                CImporter::DestroyImporter(Importer);
            }
            return Meshes;
        }
    };

    FJsonValue ParseJson(FStringView Text)
    {
        FJsonValue Value;
        EXPECT_TRUE(FJsonValue::Parse(Text, Value));
        return Value;
    }

    // Both props in one material called Wood, whose definition the caller completes.
    FString WoodenProps(FStringView Definition)
    {
        FString Source(kTwoPropsGLTF);
        Source.ReplaceInline(R"("indices":2})", R"("indices":2,"material":0})");
        Source.ReplaceInline(R"("scene":0,)", Format(R"("scene":0,"materials":[{{"name":"Wood",{}}}],)", Definition));
        return Source;
    }

    constexpr const char* kRedWood  = R"("pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1],"metallicFactor":0,"roughnessFactor":0.75})";
    constexpr const char* kBlueWood = R"("pbrMetallicRoughness":{"baseColorFactor":[0,0,1,1],"metallicFactor":1,"roughnessFactor":0.25})";

    // Brings the masters its material asks for, since nothing in a test run can compile one.
    struct FWoodFixture : FImportFixture
    {
        FWoodFixture()
        {
            WriteSource(*WoodenProps(kRedWood));
            AddMaster("/Game/Materials/M_Imported", false);
            AddMaster("/Game/Materials/M_Imported_TwoSided", true);
        }

        void AddMaster(const char* Path, bool bTwoSided)
        {
            const TStrongObjectPtr<CMaterial> Master = CFactory::CreateNewOf<CMaterial>(Path);
            ASSERT_TRUE(Master.IsValid());
            Created.Add(Master);
            Master->bTwoSided = bTwoSided;
            AddParameter(*Master, "BaseColorFactor", EMaterialParameterType::Vector, 0);
            AddParameter(*Master, "MetallicFactor", EMaterialParameterType::Scalar, 0);
            AddParameter(*Master, "RoughnessFactor", EMaterialParameterType::Scalar, 1);
            // Loading only looks at the parameters of a material that says it was compiled once.
            Master->SourceHash = 1;
            Master->PostLoad();
            ASSERT_TRUE(CPackage::SavePackage(Master->GetPackage(), Master->GetPackage()->GetPackagePath()));
            FAssetRegistry::Get().AssetCreated(Master.Get());
        }

        static void AddParameter(CMaterial& Master, const FName& Name, EMaterialParameterType Type, uint16 Index)
        {
            SMaterialParameter& Parameter = Master.Parameters.EmplaceGetRef();
            Parameter.ParameterName = Name;
            Parameter.Type = Type;
            Parameter.Index = Index;
        }
    };

    CMaterialInstance* MaterialOf(const CMesh* Mesh)
    {
        return Mesh->GetNumMaterials() > 0 ? Cast<CMaterialInstance>(Mesh->GetMaterialAtSlot(0)) : nullptr;
    }

    void Reimport(CMesh* Mesh, FStringView Source = {})
    {
        FImportRequest Request;
        FString Error;
        CImporter* Reimporter = ImportPipeline::CreateReimporter(Mesh, Source, Request, Error);
        ASSERT_NE(Reimporter, nullptr) << *Error;
        ASSERT_TRUE(Reimporter->ParseSource(Request, Error, nullptr)) << *Error;
        EXPECT_TRUE(Reimporter->Reimport(Mesh, Request, nullptr));
        CImporter::DestroyImporter(Reimporter);
        MainThread::ProcessQueue();
    }

    FVector4 ColorOf(const CMaterialInstance* Material)
    {
        const SMaterialParameterOverride* Color = Material->FindOverride("BaseColorFactor");
        return Color != nullptr ? Color->Vector : FVector4(0.0f);
    }

    float ScalarOf(const CMaterialInstance* Material, const FName& Name)
    {
        const SMaterialParameterOverride* Value = Material->FindOverride(Name);
        return Value != nullptr ? Value->Scalar : -1.0f;
    }

    bool HasAsset(FStringView Path)
    {
        return FAssetRegistry::Get().GetAssetByPath(Path) != nullptr;
    }

    const FVector4 kRed(1.0f, 0.0f, 0.0f, 1.0f);
    const FVector4 kBlue(0.0f, 0.0f, 1.0f, 1.0f);

    TEST(ImportPipeline, AReimportChangesAMaterialInPlaceAndKeepsWhatWasSetByHand)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        CMaterialInstance* Wood = MaterialOf(Meshes[0]);
        ASSERT_NE(Wood, nullptr);
        ASSERT_EQ(MaterialOf(Meshes[1]), Wood);
        Wood->SetScalarValue("RoughnessFactor", 0.5f);
        Wood->SetOverrideEnabled("MetallicFactor", false);

        Fixture.WriteSource(*WoodenProps(kBlueWood));
        Reimport(Meshes[0]);

        EXPECT_EQ(MaterialOf(Meshes[0]), Wood);
        EXPECT_EQ(ColorOf(Wood), kBlue);
        EXPECT_FLOAT_EQ(ScalarOf(Wood, "RoughnessFactor"), 0.5f);
        EXPECT_FALSE(Wood->IsOverrideEnabled("MetallicFactor"));
        EXPECT_TRUE(HasAsset("/Game/Materials/MI_Wood"));
        EXPECT_FALSE(HasAsset("/Game/Materials/MI_Wood_1"));
        EXPECT_FALSE(Wood->GetPackage()->IsDirty()) << "what a reimport changed is saved with it";

        // Still by hand after a reimport went past it.
        Fixture.WriteSource(*WoodenProps(kRedWood));
        Reimport(Meshes[1]);
        EXPECT_EQ(MaterialOf(Meshes[1]), Wood);
        EXPECT_EQ(ColorOf(Wood), kRed);
        EXPECT_FLOAT_EQ(ScalarOf(Wood, "RoughnessFactor"), 0.5f);
    }

    TEST(ImportPipeline, ImportingOverAMeshChangesItsMaterialInPlaceToo)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        CMaterialInstance* Wood = MaterialOf(Meshes[0]);
        ASSERT_NE(Wood, nullptr);
        Wood->SetScalarValue("RoughnessFactor", 0.5f);

        Fixture.bReplaceExisting = true;
        Fixture.WriteSource(*WoodenProps(kBlueWood));
        Fixture.Import({});
        MainThread::ProcessQueue();

        EXPECT_EQ(MaterialOf(Meshes[0]), Wood);
        EXPECT_EQ(MaterialOf(Meshes[1]), Wood);
        EXPECT_EQ(ColorOf(Wood), kBlue);
        EXPECT_FLOAT_EQ(ScalarOf(Wood, "RoughnessFactor"), 0.5f);
        EXPECT_FALSE(HasAsset("/Game/Materials/MI_Wood_1"));
    }

    TEST(ImportPipeline, AMaterialMovesToTheMasterItsSourceNowAsksFor)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        CMaterialInstance* Wood = MaterialOf(Meshes[0]);
        ASSERT_NE(Wood, nullptr);
        ASSERT_FALSE(Wood->GetMaterial()->bTwoSided);

        Fixture.WriteSource(*WoodenProps(Format(R"("doubleSided":true,{})", kRedWood)));
        Reimport(Meshes[0]);

        EXPECT_EQ(MaterialOf(Meshes[0]), Wood);
        EXPECT_TRUE(Wood->GetMaterial()->bTwoSided);
        EXPECT_EQ(ColorOf(Wood), kRed);
    }

    TEST(ImportPipeline, AMaterialTwoFilesShareSplitsWhenOnlyOneOfThemChanges)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Props = Fixture.Import({});
        ASSERT_EQ(Props.Num(), 2);
        CMaterialInstance* Wood = MaterialOf(Props[0]);
        ASSERT_NE(Wood, nullptr);

        const FString PropsPath = Fixture.SourcePath;
        Fixture.SourcePath = PropsPath + ".barn.gltf";
        Fixture.Destination = "/Game/Barn";
        Fixture.WriteSource(*WoodenProps(kRedWood));
        const TVector<CMesh*> Barn = Fixture.Import({});
        ASSERT_EQ(Barn.Num(), 2);
        ASSERT_EQ(MaterialOf(Barn[0]), Wood) << "two files that agree share the one instance";
        Wood->SetScalarValue("RoughnessFactor", 0.5f);

        Fixture.WriteSource(*WoodenProps(kBlueWood));
        Reimport(Barn[0]);
        CMaterialInstance* BarnWood = MaterialOf(Barn[0]);
        ASSERT_NE(BarnWood, nullptr);
        Fixture.Created.Add(BarnWood);
        EXPECT_NE(BarnWood, Wood);
        EXPECT_EQ(ColorOf(Wood), kRed) << "the other file never changed";
        EXPECT_EQ(ColorOf(BarnWood), kBlue);
        EXPECT_FLOAT_EQ(ScalarOf(BarnWood, "RoughnessFactor"), 0.5f) << "what was set by hand goes along";

        Reimport(Barn[1]);
        EXPECT_EQ(MaterialOf(Barn[1]), BarnWood);

        Fixture.WriteSource(*WoodenProps(R"("pbrMetallicRoughness":{"baseColorFactor":[0,1,0,1]})"));
        Reimport(Barn[0]);
        EXPECT_EQ(MaterialOf(Barn[0]), BarnWood);
        EXPECT_EQ(ColorOf(BarnWood), FVector4(0.0f, 1.0f, 0.0f, 1.0f));
        EXPECT_FALSE(HasAsset("/Game/Materials/MI_Wood_2"));

        Filesystem::RemoveFile(Fixture.Source());
        Fixture.SourcePath = PropsPath;
    }

    TEST(ImportPipeline, AMaterialFromBeforeRecordsKeepsItsEditsWhileTheFileIsUnchanged)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        CMaterialInstance* Wood = MaterialOf(Meshes[0]);
        ASSERT_NE(Wood, nullptr);
        Wood->SourceRecord = {};
        Wood->SetScalarValue("RoughnessFactor", 0.5f);

        Reimport(Meshes[0]);
        EXPECT_EQ(MaterialOf(Meshes[0]), Wood);
        EXPECT_FLOAT_EQ(ScalarOf(Wood, "RoughnessFactor"), 0.5f);

        Fixture.WriteSource(*WoodenProps(kBlueWood));
        Reimport(Meshes[0]);
        EXPECT_EQ(MaterialOf(Meshes[0]), Wood);
        EXPECT_EQ(ColorOf(Wood), kBlue);
        EXPECT_FLOAT_EQ(ScalarOf(Wood, "RoughnessFactor"), 0.5f);
    }

    TEST(ImportPipeline, ASlotAssignedByHandLeavesNoMaterialBehind)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        const TStrongObjectPtr<CMaterialInstance> Own = CFactory::CreateNewOf<CMaterialInstance>("/Game/MI_Own");
        ASSERT_TRUE(Own.IsValid());
        Fixture.Created.Add(Own);
        Meshes[0]->SetMaterialAtSlot(0, Own.Get());

        Fixture.WriteSource(*WoodenProps(kBlueWood));
        Reimport(Meshes[0]);
        EXPECT_EQ(MaterialOf(Meshes[0]), Own.Get());
        EXPECT_FALSE(HasAsset("/Game/Materials/MI_Wood_1"));
        EXPECT_EQ(ColorOf(MaterialOf(Meshes[1])), kRed);
    }

    TEST(ImportPipeline, AMaterialSavesItsRecordBesideTheOneEveryAssetKeeps)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        CMaterialInstance* Wood = MaterialOf(Meshes[0]);
        ASSERT_NE(Wood, nullptr);
        ASSERT_TRUE(Wood->SourceRecord.IsSet());
        SImportRecord Asset;
        Asset.SourceHash = 7;
        Wood->SetImportRecord(Asset);

        TVector<uint8> Bytes;
        FMemoryWriter Writer(Bytes);
        Wood->Serialize(Writer);
        const TStrongObjectPtr<CMaterialInstance> Read = NewObject<CMaterialInstance>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        FMemoryReader Reader(Bytes);
        Read->Serialize(Reader);

        EXPECT_EQ(Read->GetImportRecord().SourceHash, 7u);
        EXPECT_TRUE(Read->SourceRecord.HasSameSource(Wood->SourceRecord));
        EXPECT_EQ(Read->SourceRecord.Parameters.Num(), 3);
    }

    // Two by one pixels, the first solid and the second with the alpha the name says.
    constexpr const char* kSolidPixels = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAEUlEQVR4nGM8kWL0n4GBgQEADzUCX4ADcKsAAAAASUVORK5CYII=";
    constexpr const char* kHolePixels  = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAEUlEQVR4nGM8kWL0n4GBgREADzYCYDf14VQAAAAASUVORK5CYII=";
    constexpr const char* kGlassPixels = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAABCAYAAAD0In+KAAAAEUlEQVR4nGM8kWL0n4GBoREAD7YC4PTFQGgAAAAASUVORK5CYII=";

    // A blended wood whose texture is held inside the file and asks for hard pixels.
    FString TexturedWood(const char* Pixels, FStringView Factor = "1")
    {
        const FString Look = Format(R"("alphaMode":"BLEND","pbrMetallicRoughness":{{"baseColorFactor":[1,1,1,{}],"baseColorTexture":{{"index":0}}}})", Factor);
        FString Source = WoodenProps(Look);
        Source.ReplaceInline(R"("scene":0,)", Format(R"("scene":0,"textures":[{{"source":0,"sampler":0}}],"samplers":[{{"magFilter":9728,"wrapS":33071}}],"images":[{{"uri":"data:image/png;base64,{}"}}],)", Pixels));
        return Source;
    }

    // What the settings make of the parsed material, since a test run cannot compile a master to look at.
    Import::Mesh::FMeshImportMaterial SettleWood(const FString& Source, FStringView Settings)
    {
        FImportFixture Fixture;
        Fixture.WriteSource(*Source);
        FString Error;
        CImporter* Importer = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), { nullptr, ParseJson(Settings) }, Error);
        Import::Mesh::FMeshImportMaterial Wood;
        if (Importer == nullptr || !Importer->ParseSource(Fixture.Request(), Error, nullptr))
        {
            ADD_FAILURE() << *Error;
            return Wood;
        }
        CMeshImporter* Meshes = Cast<CMeshImporter>(Importer);
        Meshes->SettleSourceMaterials();
        if (Meshes->GetSourceData().Materials.Num() == 1)
        {
            Wood = Meshes->GetSourceData().Materials[0];
        }
        CImporter::DestroyImporter(Importer);
        return Wood;
    }

    TEST(ImportPipeline, ABlendedMaterialTakesTheModeItsTextureCallsFor)
    {
        using Import::Mesh::EImportAlphaMode;
        constexpr FStringView kFromTexture = R"({"Transparency":"FromTexture","CutoutThreshold":0.2})";

        EXPECT_EQ(SettleWood(TexturedWood(kSolidPixels), "{}").AlphaMode, EImportAlphaMode::Blend) << "as authored unless asked";
        EXPECT_EQ(SettleWood(TexturedWood(kSolidPixels), kFromTexture).AlphaMode, EImportAlphaMode::Opaque);
        EXPECT_EQ(SettleWood(TexturedWood(kGlassPixels), kFromTexture).AlphaMode, EImportAlphaMode::Blend);
        EXPECT_EQ(SettleWood(TexturedWood(kSolidPixels, "0.5"), kFromTexture).AlphaMode, EImportAlphaMode::Blend) << "faded as a whole";

        const Import::Mesh::FMeshImportMaterial Cut = SettleWood(TexturedWood(kHolePixels), kFromTexture);
        EXPECT_EQ(Cut.AlphaMode, EImportAlphaMode::Mask);
        EXPECT_FLOAT_EQ(Cut.AlphaCutoff, 0.2f);
    }

    TEST(ImportPipeline, TheTextureFilterKeepsHowTheTextureRepeats)
    {
        using Import::Mesh::EImportSampler;
        const FString Source = TexturedWood(kSolidPixels);
        EXPECT_EQ(SettleWood(Source, "{}").Samplers[0], EImportSampler::PointClamp);
        EXPECT_EQ(SettleWood(Source, R"({"TextureFilter":"Smooth"})").Samplers[0], EImportSampler::LinearClamp);
        EXPECT_EQ(SettleWood(WoodenProps(kRedWood), R"({"TextureFilter":"Sharp"})").Samplers[0], EImportSampler::PointWrap);
    }

    TEST(ImportPipeline, MaterialsKeptOutOfTheWeatherGetTheirOwnMaster)
    {
        FWoodFixture Fixture;
        const TStrongObjectPtr<CMaterial> Dry = CFactory::CreateNewOf<CMaterial>("/Game/Materials/M_Imported_NoWeather");
        Fixture.Created.Add(Dry);
        Dry->bReceivesWeather = false;
        ASSERT_TRUE(CPackage::SavePackage(Dry->GetPackage(), Dry->GetPackage()->GetPackagePath()));
        FAssetRegistry::Get().AssetCreated(Dry.Get());

        const TVector<CMesh*> Meshes = Fixture.Import({ nullptr, ParseJson(R"({"bReceivesWeather":false})") });
        ASSERT_EQ(Meshes.Num(), 2);
        ASSERT_NE(MaterialOf(Meshes[0]), nullptr);
        EXPECT_EQ(MaterialOf(Meshes[0])->GetMaterial(), Dry.Get());
    }

    TEST(ImportPipeline, AReimportThatChangesNothingLeavesTheFilesAlone)
    {
        FWoodFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        const FString MeshFile = Format("{}", VFS::ResolvePath(Meshes[0]->GetPackage()->GetPackagePath()));
        const FString WoodFile = Format("{}/Materials/MI_Wood.lasset", Fixture.Mount.Dir);
        const auto Saved = [&]
        {
            TVector<int64> Times;
            for (const FString& File : { MeshFile, WoodFile })
            {
                Times.Add(Filesystem::LastWriteTime(File));
                EXPECT_NE(Times.Last(), 0) << *File;
            }
            return Times;
        };
        const auto Save = [&]
        {
            // File times are coarse enough that a write right after another could look like none.
            Threading::Sleep(30);
            CPackage* Package = Meshes[0]->GetPackage();
            ASSERT_TRUE(CPackage::SavePackage(Package, Package->GetPackagePath()));
        };
        Save();
        const TVector<int64> Before = Saved();

        Reimport(Meshes[0]);
        Save();
        EXPECT_EQ(Saved(), Before);

        Fixture.WriteSource(*WoodenProps(kBlueWood));
        Reimport(Meshes[0]);
        Save();
        EXPECT_NE(Saved()[0], Before[0]);
        EXPECT_NE(Saved()[1], Before[1]);
    }

    TEST(ImportPipeline, NewImportersStartFromDefaultsWhateverAnEarlierOneChose)
    {
        FImportFixture Fixture;
        FString Error;
        CImporter* First = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
        ASSERT_NE(First, nullptr);
        Cast<CMeshImporter>(First)->Scale = 7.0f;
        CImporter::DestroyImporter(First);

        CImporter* Second = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
        ASSERT_NE(Second, nullptr);
        EXPECT_FLOAT_EQ(Cast<CMeshImporter>(Second)->Scale, 1.0f);
        CImporter::DestroyImporter(Second);
    }

    TEST(ImportPipeline, UnknownSettingIsRefused)
    {
        FImportFixture Fixture;
        FString Error;
        CImporter* Importer = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(),
                                                             { nullptr, ParseJson(R"({"Scael": 2})") }, Error);
        EXPECT_EQ(Importer, nullptr);
        EXPECT_TRUE(Error.View().Contains("Scael")) << *Error;
    }

    TEST(ImportPipeline, ReimportReplaysTheRecordedSettings)
    {
        FImportFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({ nullptr, ParseJson(R"({"Scale": 3})") });
        ASSERT_FALSE(Meshes.IsEmpty());

        const SImportRecord& Record = Meshes[0]->GetImportRecord();
        ASSERT_TRUE(Record.IsSet());
        EXPECT_EQ(Record.Importer, CGLTFImporter::StaticClass()->GetName());
        EXPECT_TRUE(Record.Overrides.View().Contains("Scale")) << *Record.Overrides;
        EXPECT_NE(Record.SourceHash, 0u);

        FImportRequest Request;
        FString Error;
        CImporter* Reimporter = ImportPipeline::CreateReimporter(Meshes[0], FStringView(), Request, Error);
        ASSERT_NE(Reimporter, nullptr) << *Error;
        EXPECT_FLOAT_EQ(Cast<CMeshImporter>(Reimporter)->Scale, 3.0f);
        EXPECT_EQ(Request.SourcePath.View(), Fixture.Source());
        CImporter::DestroyImporter(Reimporter);
    }

    TEST(ImportPipeline, ReimportingAMergedMeshKeepsEachPieceWhereTheSourcePlacedIt)
    {
        FImportFixture Fixture;
        FString Source(kTwoPropsGLTF);
        Source.ReplaceInline(R"("mesh":1}])", R"("mesh":1,"translation":[10,0,0]}])");
        Fixture.WriteSource(*Source);

        const TVector<CMesh*> Meshes = Fixture.Import({ nullptr, ParseJson(R"({"bMergeMeshes": true})") });
        ASSERT_EQ(Meshes.Num(), 1);
        EXPECT_NEAR(Meshes[0]->GetAABB().GetSize().x, 13.0f, 1e-3f);

        FImportRequest Request;
        FString Error;
        CImporter* Reimporter = ImportPipeline::CreateReimporter(Meshes[0], FStringView(), Request, Error);
        ASSERT_NE(Reimporter, nullptr) << *Error;
        ASSERT_TRUE(Reimporter->ParseSource(Request, Error, nullptr)) << *Error;
        EXPECT_TRUE(Reimporter->Reimport(Meshes[0], Request, nullptr));
        CImporter::DestroyImporter(Reimporter);

        EXPECT_NEAR(Meshes[0]->GetAABB().GetSize().x, 13.0f, 1e-3f);
    }

    TEST(ImportPipeline, ReimportingOneMeshOfSeveralTakesItsOwnNewShape)
    {
        FImportFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        EXPECT_NEAR(Meshes[1]->GetAABB().GetSize().x, 3.0f, 1e-3f);

        FImportRequest Request;
        FString Error;
        CImporter* Reimporter = ImportPipeline::CreateReimporter(Meshes[1], FStringView(), Request, Error);
        ASSERT_NE(Reimporter, nullptr) << *Error;
        Cast<CMeshImporter>(Reimporter)->Scale = 2.0f;
        ASSERT_TRUE(Reimporter->ParseSource(Request, Error, nullptr)) << *Error;
        EXPECT_TRUE(Reimporter->Reimport(Meshes[1], Request, nullptr));
        CImporter::DestroyImporter(Reimporter);

        EXPECT_NEAR(Meshes[1]->GetAABB().GetSize().x, 6.0f, 1e-3f);
        EXPECT_NEAR(Meshes[0]->GetAABB().GetSize().x, 1.0f, 1e-3f);
        EXPECT_GT(Meshes[1]->GetNumMaterials(), 0u);
    }

    TEST(ImportPipeline, ReimportLeavesAMeshAloneWhenNoneInTheFileHasItsName)
    {
        FImportFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);

        FString Source(kTwoPropsGLTF);
        Source.ReplaceInline(R"("name":"Prop")", R"("name":"Lamp")");
        Source.ReplaceInline(R"("name":"Prop_noimp")", R"("name":"Chair")");
        Fixture.WriteSource(*Source);

        FImportRequest Request;
        FString Error;
        CImporter* Reimporter = ImportPipeline::CreateReimporter(Meshes[1], FStringView(), Request, Error);
        ASSERT_NE(Reimporter, nullptr) << *Error;
        ASSERT_TRUE(Reimporter->ParseSource(Request, Error, nullptr)) << *Error;
        EXPECT_FALSE(Reimporter->Reimport(Meshes[1], Request, nullptr));
        CImporter::DestroyImporter(Reimporter);
        EXPECT_NEAR(Meshes[1]->GetAABB().GetSize().x, 3.0f, 1e-3f);
    }

    // A triangle that follows the Leg alone, on a Root with an Arm and a Leg.
    constexpr const char* kRigGLTF = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,3]}],"nodes":[{"name":"Root","children":[1,2]},{"name":"Arm","translation":[1,0,0]},{"name":"Leg","translation":[0,1,0]},{"name":"Body","mesh":0,"skin":0}],"skins":[{"joints":[0,1,2]}],"animations":[{"name":"Walk","channels":[{"sampler":0,"target":{"node":2,"path":"translation"}}],"samplers":[{"input":5,"output":6}]}],"meshes":[{"name":"Body","primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":3},"indices":4}]}],"buffers":[{"byteLength":80,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAEAAAAAAAgAAAAIAAAACAAAAAQAAAAEAAAABAAAA/wAAAP8AAAD/AAAAAAABAAIAAAA="}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12},{"buffer":0,"byteOffset":48,"byteLength":12},{"buffer":0,"byteOffset":60,"byteLength":12},{"buffer":0,"byteOffset":72,"byteLength":6}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,2,0]},{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":2,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":3,"componentType":5121,"normalized":true,"count":3,"type":"VEC4"},{"bufferView":4,"componentType":5123,"count":3,"type":"SCALAR"},{"bufferView":0,"byteOffset":8,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},{"bufferView":0,"componentType":5126,"count":2,"type":"VEC3"}]})";

    // The same rig with the Leg numbered before the Arm.
    FString LegFirst()
    {
        FString Source(kRigGLTF);
        Source.ReplaceInline(R"("joints":[0,1,2])", R"("joints":[0,2,1])");
        Source.ReplaceInline(R"("JOINTS_0":1)", R"("JOINTS_0":2)");
        return Source;
    }

    CSkeleton* SkeletonOf(CMesh* Mesh)
    {
        CSkeletalMesh* Skinned = Cast<CSkeletalMesh>(Mesh);
        return Skinned != nullptr ? Skinned->Skeleton.Get() : nullptr;
    }

    FName FollowedBone(CMesh* Mesh)
    {
        const CSkeleton* Skeleton = SkeletonOf(Mesh);
        const TVector<uint32>& Bones = Mesh->GetMeshResource().MeshletData.MeshletBoneIndices;
        if (Skeleton == nullptr || Bones.Num() != 1 || !Skeleton->GetSkeletonResource()->IsBoneIndexValid(static_cast<int32>(Bones[0])))
        {
            return FName();
        }
        return Skeleton->GetSkeletonResource()->GetBone(static_cast<int32>(Bones[0])).Name;
    }

    struct FRigFixture : FImportFixture
    {
        FRigFixture() { WriteSource(kRigGLTF); }

        void ImportOver(const FString& Source, const ImportPipeline::FImportSetup& Setup = {})
        {
            WriteSource(*Source);
            bReplaceExisting = true;
            EXPECT_TRUE(Import(Setup).IsEmpty());
            MainThread::ProcessQueue();
        }

        CAnimation* FirstClip() const
        {
            const auto Clip = Algo::FindIf(Created, [](const TStrongObjectPtr<CObject>& Object) { return Cast<CAnimation>(Object.Get()) != nullptr; });
            return Clip != Created.end() ? Cast<CAnimation>(Clip->Get()) : nullptr;
        }

        int32 CountSkeletons() const
        {
            return static_cast<int32>(Algo::CountIf(Created, [](const TStrongObjectPtr<CObject>& Object) { return Cast<CSkeleton>(Object.Get()) != nullptr; }));
        }
    };

    TEST(ImportPipeline, ImportingOverASkinnedMeshFollowsTheSameBonesWhateverTheirNewOrder)
    {
        FRigFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 1);
        CSkeleton* Skeleton = SkeletonOf(Meshes[0]);
        ASSERT_NE(Skeleton, nullptr);
        ASSERT_EQ(FollowedBone(Meshes[0]), FName("Leg"));
        ASSERT_NE(Fixture.FirstClip(), nullptr);

        Fixture.ImportOver(LegFirst());
        EXPECT_EQ(FollowedBone(Meshes[0]), FName("Leg"));
        EXPECT_EQ(SkeletonOf(Meshes[0]), Skeleton);
        EXPECT_EQ(Fixture.FirstClip()->Skeleton.Get(), Skeleton);
        EXPECT_EQ(Fixture.CountSkeletons(), 1);
    }

    TEST(ImportPipeline, PaintedClothSurvivesAReimportAndAnImportOver)
    {
        FRigFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 1);
        CSkeletalMesh* Skinned = Cast<CSkeletalMesh>(Meshes[0]);
        const FSkinnedSurface Surface(Skinned->GetMeshResource());
        FClothMap Map;
        Map.Resize(Surface.NumVertices());
        Algo::Fill(Map.Pieces, uint8(0));
        Map.Looseness[1] = 200;
        const FVector3 Loose = Surface.Positions[1];
        Skinned->SetClothPieces(Move(Map), { SClothSettings{} });

        const auto ExpectPainted = [&](const char* After)
        {
            const FClothMap& Kept = Skinned->GetMeshResource().Cloth;
            const FSkinnedSurface Now(Skinned->GetMeshResource());
            ASSERT_EQ(Kept.NumVertices(), Now.NumVertices()) << After;
            for (uint32 v = 0; v < Now.NumVertices(); ++v)
            {
                EXPECT_EQ(Kept.Looseness[v], Math::Length(Now.Positions[v] - Loose) < 1.0e-3f ? 200 : 0) << After;
                EXPECT_EQ(Kept.Pieces[v], 0) << After;
            }
            EXPECT_EQ(Skinned->ClothPieces.Num(), 1) << After;
        };

        FImportRequest Request;
        FString Error;
        CImporter* Reimporter = ImportPipeline::CreateReimporter(Skinned, FStringView(), Request, Error);
        ASSERT_NE(Reimporter, nullptr) << *Error;
        ASSERT_TRUE(Reimporter->ParseSource(Request, Error, nullptr)) << *Error;
        EXPECT_TRUE(Reimporter->Reimport(Skinned, Request, nullptr));
        CImporter::DestroyImporter(Reimporter);
        ExpectPainted("reimport");

        Fixture.ImportOver(LegFirst());
        ExpectPainted("import over");
    }

    TEST(ImportPipeline, ImportingADifferentRigOverASkinnedMeshBringsItsSkeleton)
    {
        FRigFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 1);
        ASSERT_NE(Fixture.FirstClip(), nullptr);

        FString Source = LegFirst();
        Source.ReplaceInline(R"("name":"Root")", R"("name":"Trunk")");
        Source.ReplaceInline(R"("name":"Arm")", R"("name":"Branch")");
        Source.ReplaceInline(R"("name":"Leg")", R"("name":"Twig")");
        Fixture.ImportOver(Source);
        EXPECT_EQ(FollowedBone(Meshes[0]), FName("Twig"));
        EXPECT_EQ(Fixture.FirstClip()->Skeleton.Get(), SkeletonOf(Meshes[0]));
        EXPECT_EQ(Fixture.CountSkeletons(), 2);
    }

    TEST(ImportPipeline, ImportingOverASkinnedMeshMovesItToAChosenSkeleton)
    {
        FRigFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        Fixture.Destination = "/Game/Other";
        Fixture.WriteSource(*LegFirst());
        const TVector<CMesh*> Others = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 1);
        ASSERT_EQ(Others.Num(), 1);
        CSkeleton* Chosen = SkeletonOf(Others[0]);

        FString Error;
        Fixture.Destination = "/Game/TwoProps";
        CImporter* Template = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
        ASSERT_NE(Template, nullptr) << *Error;
        Cast<CMeshImporter>(Template)->TargetSkeleton = Chosen;
        const FJsonValue Patch = ImportPipeline::SettingsFromDefaults(Template);
        CImporter::DestroyImporter(Template);

        Fixture.ImportOver(FString(kRigGLTF), { nullptr, Patch });
        EXPECT_EQ(SkeletonOf(Meshes[0]), Chosen);
        EXPECT_EQ(FollowedBone(Meshes[0]), FName("Leg"));
    }

    TEST(ImportPipeline, ImportingOverMeshesOnDifferentSkeletonsKeepsEachOnItsOwn)
    {
        FRigFixture Fixture;
        Fixture.Destination = "/Game/Other";
        Fixture.WriteSource(*LegFirst());
        const TVector<CMesh*> Others = Fixture.Import({});
        ASSERT_EQ(Others.Num(), 1);
        CSkeleton* Other = SkeletonOf(Others[0]);

        FString Source(kRigGLTF);
        Source.ReplaceInline(R"("nodes":[0,3])", R"("nodes":[0,3,4])");
        Source.ReplaceInline(R"({"name":"Body","mesh":0,"skin":0})", R"({"name":"Body","mesh":0,"skin":0},{"name":"Hat","mesh":1,"skin":0})");
        Source.ReplaceInline(R"(]}],"buffers")", R"(]},{"name":"Hat","primitives":[{"attributes":{"POSITION":0,"JOINTS_0":2,"WEIGHTS_0":3},"indices":4}]}],"buffers")");
        Fixture.Destination = "/Game/TwoProps";
        Fixture.WriteSource(*Source);
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_EQ(Meshes.Num(), 2);
        CSkeleton* Own = SkeletonOf(Meshes[0]);
        Cast<CSkeletalMesh>(Meshes[1])->Skeleton = Other;
        Cast<CSkeletalMesh>(Meshes[1])->RemapJointIndicesToSkeleton();
        ASSERT_EQ(FollowedBone(Meshes[1]), FName("Arm"));

        Fixture.ImportOver(Source);
        EXPECT_EQ(SkeletonOf(Meshes[0]), Own);
        EXPECT_EQ(SkeletonOf(Meshes[1]), Other);
        EXPECT_EQ(FollowedBone(Meshes[0]), FName("Leg"));
        EXPECT_EQ(FollowedBone(Meshes[1]), FName("Arm"));
    }

    TEST(ImportPipeline, StatusNoticesSourceAndRuleChanges)
    {
        FImportFixture Fixture;
        const TVector<CMesh*> Meshes = Fixture.Import({});
        ASSERT_FALSE(Meshes.IsEmpty());
        CMesh* Mesh = Meshes[0];

        FString Detail;
        EXPECT_EQ(ImportPipeline::GetImportStatus(Mesh, Detail), ImportPipeline::EImportStatus::UpToDate) << *Detail;

        // A preset made from an importer with Scale 2, then a rule that lays it over this file.
        FString Error;
        CImporter* Source = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), { nullptr, ParseJson(R"({"Scale": 2})") }, Error);
        ASSERT_NE(Source, nullptr);
        TStrongObjectPtr<CImportPreset> Preset = ImportPipeline::CreatePreset(Source, "/Game/IP_Half", Error);
        CImporter::DestroyImporter(Source);
        ASSERT_TRUE(Preset.IsValid()) << *Error;
        Fixture.Created.Add(TStrongObjectPtr<CObject>(Preset.Get()));

        CImportSettings* Settings = GetMutableDefault<CImportSettings>();
        const TVector<SImportRule> SavedRules = Settings->Rules;
        SImportRule Rule;
        Rule.Name = "Props";
        Rule.SourcePattern = "TwoProps_*.gltf";
        Rule.Preset = TSoftObjectPtr<CImportPreset>(Preset.Get());
        Settings->Rules.Add(Rule);

        EXPECT_EQ(ImportPipeline::GetImportStatus(Mesh, Detail), ImportPipeline::EImportStatus::SettingsChanged) << *Detail;

        CImporter* Ruled = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
        ASSERT_NE(Ruled, nullptr);
        EXPECT_FLOAT_EQ(Cast<CMeshImporter>(Ruled)->Scale, 2.0f);
        ASSERT_EQ(Ruled->Provenance.Rules.Num(), 1);
        EXPECT_EQ(Ruled->Provenance.Rules[0], FString("Props"));
        CImporter::DestroyImporter(Ruled);

        Settings->Rules = SavedRules;
        EXPECT_EQ(ImportPipeline::GetImportStatus(Mesh, Detail), ImportPipeline::EImportStatus::UpToDate) << *Detail;

        Fixture.WriteSource(*(FString(kTwoPropsGLTF) + " "));
        EXPECT_EQ(ImportPipeline::GetImportStatus(Mesh, Detail), ImportPipeline::EImportStatus::SourceChanged) << *Detail;
    }

    TEST(ImportPipeline, AProcessorGivenWithoutDataKeepsItsDefaults)
    {
        CImporter* Importer = CImporter::CreateImporterOfClass(CGLTFImporter::StaticClass());
        ASSERT_NE(Importer, nullptr);

        FString Error;
        FJsonValue Patch;
        ASSERT_TRUE(FJsonValue::Parse(R"({"Processors": [{"StructType": "SSkipMeshesProcessor", "Data": {}}]})", Patch));
        ASSERT_TRUE(ImportPipeline::ApplySettings(Importer, Patch, Error)) << *Error;
        ASSERT_EQ(Importer->Processors.Num(), 1);
        const SSkipMeshesProcessor* Skip = Importer->Processors[0].GetPtr<SSkipMeshesProcessor>();
        ASSERT_NE(Skip, nullptr);
        EXPECT_EQ(Skip->Patterns.Num(), SSkipMeshesProcessor().Patterns.Num());
        CImporter::DestroyImporter(Importer);
    }

    TEST(ImportPipeline, ProcessorsSkipMeshesAndFitHeight)
    {
        FImportFixture Fixture;
        CImporter* Importer = nullptr;
        {
            FString Error;
            CImporter* Template = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
            ASSERT_NE(Template, nullptr);
            Template->Processors.EmplaceGetRef().InitializeAs<SSkipMeshesProcessor>();
            Template->Processors.EmplaceGetRef().InitializeAs<SFitToHeightProcessor>().TargetHeight = 1.0f;
            const FJsonValue Patch = ImportPipeline::SettingsFromDefaults(Template);
            CImporter::DestroyImporter(Template);

            const TVector<CMesh*> Meshes = Fixture.Import({ nullptr, Patch }, &Importer);
            ASSERT_EQ(Meshes.Num(), 1);
            EXPECT_TRUE(Meshes[0]->GetImportRecord().Overrides.View().Contains("Processors"));
        }
        ASSERT_NE(Importer, nullptr);
        ASSERT_EQ(Importer->Processors.Num(), 2);
        EXPECT_NE(Importer->Processors[0].Get(), nullptr);
        EXPECT_NE(Importer->Processors[1].Get(), nullptr);
        EXPECT_NEAR(Cast<CMeshImporter>(Importer)->Scale, 0.5f, 1e-4f);
        CImporter::DestroyImporter(Importer);
    }
}
