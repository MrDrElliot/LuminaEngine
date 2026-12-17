#include <cstring>

#include <gtest/gtest.h>

#include "ScopedTempMountTestUtil.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/Factories/Factory.h"
#include "Core/Object/ObjectCore.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Tools/Import/GLTFImporter.h"
#include "Tools/Import/ImportPipeline.h"
#include "Tools/Import/ImportPreset.h"
#include "Tools/Import/ImportProcessor.h"

using namespace Lumina;

namespace LuminaImportPipelineTests
{
    // Two triangles, Prop two meters tall and Prop_noimp, which the default skip patterns drop.
    constexpr const char* kTwoPropsGLTF = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],"nodes":[{"name":"Prop","mesh":0},{"name":"Prop_noimp","mesh":1}],"meshes":[{"name":"Prop","primitives":[{"attributes":{"POSITION":0},"indices":2}]},{"name":"Prop_noimp","primitives":[{"attributes":{"POSITION":1},"indices":2}]}],"buffers":[{"byteLength":80,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAAABAQAAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAA="}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},{"buffer":0,"byteOffset":72,"byteLength":6}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,2,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[3,1,0]},{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}]})";

    struct FImportFixture
    {
        TestUtil::FScopedTempMount Mount{ "/Game", "LuminaImportPipelineTests" };
        FString SourcePath = Format("{}/TwoProps_{}.gltf", Filesystem::GetTempDirectory(), FGuid::New().ToString());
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
            return FImportRequest{ FFixedString(*SourcePath, SourcePath.Len()), "/Game/TwoProps" };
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
                CImporterRegistry::DestroyImporter(Importer);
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

    TEST(ImportPipeline, NewImportersStartFromDefaultsWhateverAnEarlierOneChose)
    {
        FImportFixture Fixture;
        FString Error;
        CImporter* First = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
        ASSERT_NE(First, nullptr);
        Cast<CMeshImporter>(First)->Scale = 7.0f;
        CImporterRegistry::DestroyImporter(First);

        CImporter* Second = ImportPipeline::CreateImporter(CGLTFImporter::StaticClass(), Fixture.Request(), {}, Error);
        ASSERT_NE(Second, nullptr);
        EXPECT_FLOAT_EQ(Cast<CMeshImporter>(Second)->Scale, 1.0f);
        CImporterRegistry::DestroyImporter(Second);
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
        CImporterRegistry::DestroyImporter(Reimporter);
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
        CImporterRegistry::DestroyImporter(Source);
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
        CImporterRegistry::DestroyImporter(Ruled);

        Settings->Rules = SavedRules;
        EXPECT_EQ(ImportPipeline::GetImportStatus(Mesh, Detail), ImportPipeline::EImportStatus::UpToDate) << *Detail;

        Fixture.WriteSource(*(FString(kTwoPropsGLTF) + " "));
        EXPECT_EQ(ImportPipeline::GetImportStatus(Mesh, Detail), ImportPipeline::EImportStatus::SourceChanged) << *Detail;
    }

    TEST(ImportPipeline, AProcessorGivenWithoutDataKeepsItsDefaults)
    {
        CImporter* Importer = CImporterRegistry::CreateImporterOfClass(CGLTFImporter::StaticClass());
        ASSERT_NE(Importer, nullptr);

        FString Error;
        FJsonValue Patch;
        ASSERT_TRUE(FJsonValue::Parse(R"({"Processors": [{"StructType": "SSkipMeshesProcessor", "Data": {}}]})", Patch));
        ASSERT_TRUE(ImportPipeline::ApplySettings(Importer, Patch, Error)) << *Error;
        ASSERT_EQ(Importer->Processors.Num(), 1);
        const SSkipMeshesProcessor* Skip = Importer->Processors[0].GetPtr<SSkipMeshesProcessor>();
        ASSERT_NE(Skip, nullptr);
        EXPECT_EQ(Skip->Patterns.Num(), SSkipMeshesProcessor().Patterns.Num());
        CImporterRegistry::DestroyImporter(Importer);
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
            CImporterRegistry::DestroyImporter(Template);

            const TVector<CMesh*> Meshes = Fixture.Import({ nullptr, Patch }, &Importer);
            ASSERT_EQ(Meshes.Num(), 1);
            EXPECT_TRUE(Meshes[0]->GetImportRecord().Overrides.View().Contains("Processors"));
        }
        ASSERT_NE(Importer, nullptr);
        ASSERT_EQ(Importer->Processors.Num(), 2);
        EXPECT_NE(Importer->Processors[0].Get(), nullptr);
        EXPECT_NE(Importer->Processors[1].Get(), nullptr);
        EXPECT_NEAR(Cast<CMeshImporter>(Importer)->Scale, 0.5f, 1e-4f);
        CImporterRegistry::DestroyImporter(Importer);
    }
}
