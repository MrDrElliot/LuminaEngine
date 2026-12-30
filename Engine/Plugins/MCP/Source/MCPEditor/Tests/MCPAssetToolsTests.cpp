#include "MCPAssetTools.h"
#include "MCPToolTestUtil.h"
#include "ImportTestData.h"
#include "ScopedTempMountTestUtil.h"

#include "Agent/AgentAssetResolve.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "Assets/AssetTypes/PhysicsMaterial/PhysicsMaterial.h"
#include "Core/Object/ObjectCore.h"
#include "GUID/GUID.h"
#include "Paths/Paths.h"
#include "FileSystem/FileSystem.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

using namespace Lumina;
using namespace Lumina::MCP;

namespace MCPAssetToolsTestsInternal
{
    class MCPAssetToolsTest : public FRegisteredToolsTest
    {
    protected:

        MCPAssetToolsTest() : FRegisteredToolsTest("MCPAssetToolsTests", &RegisterToolsets<CAssetsToolset>) {}

        void SetUp() override
        {
            RegisterPendingTypes();
            FRegisteredToolsTest::SetUp();

            ASSERT_TRUE(Filesystem::MakeDirectoryTree(Mount.Dir + "/Content/Props"));

            // Package paths stay loaded between tests, so each test names its assets after itself.
            Name = testing::UnitTest::GetInstance()->current_test_info()->name();
        }

        void TearDown() override
        {
            for (const FGuid& Guid : Created)
            {
                FAssetRegistry::Get().AssetDeleted(Guid);
            }
            FRegisteredToolsTest::TearDown();
        }

        FJsonValue Create(const char* ClassName, const FString& AssetName)
        {
            const FJsonValue Info = ExpectSucceeded("assets.create", FStringView(Format(
                R"({{"ClassName":"{}","Name":"{}","Folder":"/Game/Content/Props"}})", ClassName, AssetName)))["structuredContent"];
            Created.Add(*FGuid::TryParse(Info["Guid"].AsString()));
            return Info;
        }

        // Previous and Current are JSON text, so a float compares through a parse rather than its digits.
        static float ParseFloat(const FJsonValue& JsonText)
        {
            FJsonValue Parsed;
            EXPECT_TRUE(FJsonValue::Parse(JsonText.AsString(), Parsed));
            return Parsed.AsFloat(-1.0f);
        }

        FJsonValue SetProperty(const FString& Guid, const char* Path, const FString& Value)
        {
            return ExpectSucceeded("assets.set_property", FStringView(Format(
                R"({{"Asset":"{}","Path":"{}","Value":{}}})", Guid, Path, Value)))["structuredContent"];
        }

        // A physics asset whose first body points at Guid, saved so the registry sees the import.
        void CreateReferencer(const FString& Guid)
        {
            const FString Referencer(Create("CPhysicsAsset", Name + "_User")["Guid"].AsString());
            SetProperty(Referencer, "Bodies", Format(R"([{{"PhysicsMaterial":"{}"}}])", Guid));
            ExpectSucceeded("assets.save", FStringView(Format(R"({{"Asset":"{}"}})", Referencer)));
        }

        template<typename T>
        T* Resolve(const FString& Reference)
        {
            T* Asset = nullptr;
            FString Error;
            EXPECT_TRUE(Agent::ResolveAsset<T>(FStringView(Reference), Asset, Error)) << *Error;
            return Asset;
        }

        // The two-prop glTF written outside Content, its path with forward slashes so it sits in JSON as is.
        FString WriteTwoProps()
        {
            const FFixedString Normalized = Paths::Normalize(FStringView(Mount.Dir + "/Source/" + Name + ".gltf"));
            const FString Path(*Normalized);
            EXPECT_TRUE(Filesystem::MakeDirectoryTree(FStringView(Mount.Dir + "/Source")));
            const TSpan64<const uint8> Bytes(reinterpret_cast<const uint8*>(TestUtil::kTwoPropsGLTF), static_cast<int64>(strlen(TestUtil::kTwoPropsGLTF)));
            EXPECT_TRUE(Filesystem::WriteFile(FStringView(Path), Bytes));
            return Path;
        }

        static FString Arguments(std::initializer_list<std::pair<const char*, FJsonValue>> Members)
        {
            FJsonValue Object = FJsonValue::MakeObject();
            for (const auto& [Key, Value] : Members)
            {
                Object.Set(FStringView(Key), Value);
            }
            return Object.ToString();
        }

        FJsonValue Succeed(const char* Tool, const FString& Args)
        {
            return ExpectSucceeded(FStringView(Tool), FStringView(Args))["structuredContent"];
        }

        // Every created path is deleted from the registry when the test ends.
        void Track(const FJsonValue& Paths)
        {
            for (const FJsonValue& Path : Paths.AsArray())
            {
                if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path.AsString()))
                {
                    Created.Add(Data->AssetGUID);
                }
            }
        }

        TestUtil::FScopedTempMount Mount{ "/Game", "LuminaMCPAssetToolsTests" };
        FString Name;
        TVector<FGuid> Created;
    };
}

using namespace MCPAssetToolsTestsInternal;

TEST_F(MCPAssetToolsTest, MoveRefusesADestinationOutsideScannedContent)
{
    ExpectRefused("assets.move",
        R"({"Path":"/Game/Content/Props/Barrel.lasset","DestinationFolder":"/Game/Scripts"})",
        "/Game/Content");
}

TEST_F(MCPAssetToolsTest, MoveRefusesASourceOutsideScannedContent)
{
    ExpectRefused("assets.move",
        R"({"Path":"/Engine/Resources/Shaders/X.lasset","NewName":"Y"})",
        "/Game/Content");
}

TEST_F(MCPAssetToolsTest, MoveRenamesAnAssetNamedWithoutItsExtension)
{
    const FString Guid(Create("CPhysicsMaterial", Name)["Guid"].AsString());
    const FJsonValue Moved = Succeed("assets.move", Format(R"({{"Path":"/Game/Content/Props/{}","NewName":"{}_Renamed"}})", Name, Name));
    const FString Path = Format("/Game/Content/Props/{}_Renamed.lasset", Name);

    EXPECT_EQ(FString(Moved["Path"].AsString()), Path);
    EXPECT_TRUE(VFS::Exists(FStringView(Path)));
    EXPECT_EQ(Resolve<CPhysicsMaterial>(Guid), Resolve<CPhysicsMaterial>(Path));
}

TEST_F(MCPAssetToolsTest, CreateSavesARegisteredAssetOfTheNamedClass)
{
    const FJsonValue Info = Create("CPhysicsMaterial", Name);
    const FString Path = Format("/Game/Content/Props/{}.lasset", Name);

    EXPECT_EQ(FString(Info["Path"].AsString()), Path);
    EXPECT_EQ(FString(Info["AssetClass"].AsString()), FString("CPhysicsMaterial"));
    EXPECT_TRUE(VFS::Exists(FStringView(Path)));

    const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(Created[0]);
    ASSERT_NE(Data, nullptr);
    EXPECT_EQ(FString(*Data->Path), Path);
    EXPECT_NE(Resolve<CPhysicsMaterial>(Path), nullptr);
}

TEST_F(MCPAssetToolsTest, CreateRefusesAnUnknownOrUncreatableClass)
{
    ExpectRefused("assets.create", R"({"ClassName":"CNoSuchAsset","Name":"X","Folder":"/Game/Content/Props"})",
        "Call assets.list_classes");
    ExpectRefused("assets.create", R"({"ClassName":"CObject","Name":"X","Folder":"/Game/Content/Props"})",
        "not a creatable asset class");
    EXPECT_FALSE(VFS::Exists(FStringView("/Game/Content/Props/X.lasset")));
}

TEST_F(MCPAssetToolsTest, SetPropertyAppliesTheValueAndReportsPreviousAndCurrent)
{
    const FString Guid(Create("CPhysicsMaterial", Name)["Guid"].AsString());

    const FJsonValue Result = SetProperty(Guid, "Friction", "0.9");
    EXPECT_FLOAT_EQ(ParseFloat(Result["Previous"]), 0.4f);
    EXPECT_FLOAT_EQ(ParseFloat(Result["Current"]), 0.9f);
    EXPECT_FALSE(Result["bUndoable"].AsBool());

    CPhysicsMaterial* Material = Resolve<CPhysicsMaterial>(Guid);
    ASSERT_NE(Material, nullptr);
    EXPECT_FLOAT_EQ(Material->Friction, 0.9f);

    ExpectRefused("assets.set_property", FStringView(Format(R"({{"Asset":"{}","Path":"Friction","Value":"Torch"}})", Guid)),
        "'Friction' has to be a number");
    EXPECT_FLOAT_EQ(Material->Friction, 0.9f);
}

TEST_F(MCPAssetToolsTest, DescribeReportsPropertiesAndReferencers)
{
    const FString Guid(Create("CPhysicsMaterial", Name)["Guid"].AsString());
    SetProperty(Guid, "Restitution", "0.75");
    CreateReferencer(Guid);

    const FJsonValue Described = ExpectSucceeded("assets.describe", FStringView(Format(R"({{"Asset":"{}"}})", Guid)))["structuredContent"];
    EXPECT_EQ(FString(Described["ClassName"].AsString()), FString("CPhysicsMaterial"));
    EXPECT_EQ(FString(Described["Guid"].AsString()), Guid);

    const FJsonValue& Properties = Described["Properties"];
    ASSERT_TRUE(Properties.IsObject());
    EXPECT_FLOAT_EQ(Properties["Restitution"].AsFloat(), 0.75f);
    EXPECT_EQ(FString(Properties["FrictionCombine"].AsString()), FString("Average"));

    ASSERT_EQ(Described["Referencers"].Num(), 1);
    EXPECT_EQ(FString(Described["Referencers"][0]["Name"].AsString()), Name + "_User");
}

TEST_F(MCPAssetToolsTest, DeleteRefusesWhileReferencedUnlessForced)
{
    const FString Guid(Create("CPhysicsMaterial", Name)["Guid"].AsString());
    const FString Path = Format("/Game/Content/Props/{}.lasset", Name);
    CreateReferencer(Guid);

    const FJsonValue Refused = ExpectSucceeded("assets.delete", FStringView(Format(R"({{"Asset":"{}"}})", Guid)));
    EXPECT_FALSE(Refused["structuredContent"]["bDeleted"].AsBool());
    EXPECT_EQ(Refused["structuredContent"]["Referencers"].Num(), 1);
    EXPECT_TRUE(VFS::Exists(FStringView(Path)));

    const FJsonValue Deleted = ExpectSucceeded("assets.delete", FStringView(Format(R"({{"Asset":"{}","bForce":true}})", Path)))["structuredContent"];
    EXPECT_TRUE(Deleted["bDeleted"].AsBool(false));
    EXPECT_EQ(FString(Deleted["Path"].AsString()), Path);
    EXPECT_FALSE(VFS::Exists(FStringView(Path)));
    EXPECT_EQ(FAssetRegistry::Get().GetAssetByGUID(Created[0]), nullptr);

    ExpectRefused("assets.delete", FStringView(Format(R"({{"Asset":"{}"}})", Guid)), "No asset has GUID");
}

// The registry refuses a file whose object does not carry its name, so only its path can name it for deletion.
TEST_F(MCPAssetToolsTest, DeleteRemovesAFileTheRegistryRefused)
{
    Create("CPhysicsMaterial", Name);
    TVector<uint8> Bytes;
    ASSERT_TRUE(VFS::ReadFile(Bytes, FStringView(Format("/Game/Content/Props/{}.lasset", Name))));
    const FString Refused = Format("/Game/Content/Props/{}_Refused", Name);
    const FString RefusedFile = Refused + ".lasset";
    ASSERT_TRUE(VFS::WriteFile(FStringView(RefusedFile), TSpan<const uint8>(Bytes.GetData(), Bytes.Num())));
    ASSERT_EQ(FAssetRegistry::Get().GetAssetByPath(FStringView(RefusedFile)), nullptr);

    const FJsonValue Deleted = Succeed("assets.delete", Format(R"({{"Asset":"{}"}})", Refused));
    EXPECT_TRUE(Deleted["bDeleted"].AsBool(false));
    EXPECT_EQ(FString(Deleted["Path"].AsString()), RefusedFile);
    EXPECT_FALSE(VFS::Exists(FStringView(RefusedFile)));

    ExpectRefused("assets.delete", FStringView(Format(R"({{"Asset":"{}"}})", Refused)), "neither a GUID nor an asset path");
}

TEST_F(MCPAssetToolsTest, DuplicateCopiesTheSavedAssetBesideItself)
{
    const FString Guid(Create("CPhysicsMaterial", Name)["Guid"].AsString());
    SetProperty(Guid, "Density", "250");
    ExpectSucceeded("assets.save", FStringView(Format(R"({{"Asset":"{}"}})", Guid)));

    const FString CopyPath = Format("/Game/Content/Props/{}_Copy.lasset", Name);
    const FJsonValue Result = ExpectSucceeded("assets.duplicate", FStringView(Format(R"({{"Asset":"{}"}})", Guid)))["structuredContent"];
    EXPECT_EQ(FString(Result["Path"].AsString()), CopyPath);
    EXPECT_TRUE(VFS::Exists(FStringView(CopyPath)));

    const FAssetDataPtr Copy = FAssetRegistry::Get().GetAssetByPath(FStringView(CopyPath));
    ASSERT_NE(Copy, nullptr);
    Created.Add(Copy->AssetGUID);
    EXPECT_NE(Copy->AssetGUID, Created[0]);

    CPhysicsMaterial* Duplicate = Resolve<CPhysicsMaterial>(CopyPath);
    ASSERT_NE(Duplicate, nullptr);
    EXPECT_FLOAT_EQ(Duplicate->Density, 250.0f);
}

TEST_F(MCPAssetToolsTest, ImportLaysSettingsOverDefaultsAndRecordsThem)
{
    const FString Source = WriteTwoProps();
    const FJsonValue Imported = Succeed("assets.import", Arguments({ { "Source", FStringView(Source) }, { "DestinationFolder", "/Game/Content/Props" },
        { "Settings", R"({"Scale": 2.0, "Processors": [{"StructType": "SSkipMeshesProcessor", "Data": {}}]})" } }));
    Track(Imported["Imported"]);
    ASSERT_EQ(Imported["Imported"].Num(), 1) << "a processor given no data keeps its default patterns, which skip Prop_noimp";

    const FJsonValue Status = Succeed("assets.import_status", Arguments({ { "Path", Imported["Imported"][0] } }))["Assets"][0];
    EXPECT_EQ(FString(Status["Status"].AsString()), "UpToDate");
    EXPECT_EQ(FString(Status["Source"].AsString()), Source);
    EXPECT_NE(FString(Status["Settings"].AsString()).Find("\"Scale\":2"), Constants::kIndexNone) << *FString(Status["Settings"].AsString());
}

TEST_F(MCPAssetToolsTest, ImportRefusesASettingNoImporterHas)
{
    ExpectRefused("assets.import", FStringView(Arguments({ { "Source", FStringView(WriteTwoProps()) }, { "DestinationFolder", "/Game/Content/Props" },
        { "Settings", R"({"Scael": 2.0})" } })), "'Scael' is not a setting of any importer");
}

TEST_F(MCPAssetToolsTest, ReimportReplaysTheRecordAndStatusSeesTheSourceChange)
{
    const FString Source = WriteTwoProps();
    const FJsonValue Imported = Succeed("assets.import", Arguments({ { "Source", FStringView(Source) }, { "DestinationFolder", "/Game/Content/Props" },
        { "Settings", R"({"Scale": 2.0})" } }));
    Track(Imported["Imported"]);
    ASSERT_GE(Imported["Imported"].Num(), 1);
    const FJsonValue Mesh = Imported["Imported"][0];

    const FString ChangedSource = FString(TestUtil::kTwoPropsGLTF) + " ";
    ASSERT_TRUE(Filesystem::WriteFile(FStringView(Source), TSpan64<const uint8>(reinterpret_cast<const uint8*>(*ChangedSource), ChangedSource.Len())));
    EXPECT_EQ(FString(Succeed("assets.import_status", Arguments({ { "Path", "/Game/Content/Props" }, { "bOnlyOutOfDate", true } }))["Assets"][0]["Status"].AsString()), "SourceChanged");

    ExpectRefused("assets.reimport", FStringView(Arguments({ { "Asset", Mesh }, { "Settings", R"({"Group": "UI"})" } })), "'Group' is not a setting of CGLTFImporter");
    Succeed("assets.reimport", Arguments({ { "Asset", Mesh } }));

    const FJsonValue Status = Succeed("assets.import_status", Arguments({ { "Path", Mesh } }))["Assets"][0];
    EXPECT_EQ(FString(Status["Status"].AsString()), "UpToDate");
    EXPECT_NE(FString(Status["Settings"].AsString()).Find("\"Scale\":2"), Constants::kIndexNone) << "the reimport kept the recorded scale";
}

TEST_F(MCPAssetToolsTest, SavedPresetIsUpdatedInPlaceAndResolvesThroughImportSettings)
{
    const FString PresetPath = "/Game/Content/Props/P_" + Name;
    const FJsonValue Saved = Succeed("assets.save_import_preset", Arguments({ { "Path", FStringView(PresetPath) }, { "Importer", "gltf" }, { "Settings", R"({"Scale": 3.0})" } }));
    const FAssetDataPtr Preset = FAssetRegistry::Get().GetAssetByPath(Saved["Path"].AsString());
    ASSERT_NE(Preset, nullptr);
    Created.Add(Preset->AssetGUID);

    Succeed("assets.save_import_preset", Arguments({ { "Path", FStringView(PresetPath) }, { "Importer", "CGLTFImporter" }, { "Settings", R"({"Scale": 4.0})" } }));
    EXPECT_EQ(FAssetRegistry::Get().GetAssetByPath(Saved["Path"].AsString())->AssetGUID, Preset->AssetGUID) << "saving again updates the same preset";

    const FJsonValue Resolved = Succeed("assets.import_settings", Arguments({ { "Source", FStringView(WriteTwoProps()) }, { "DestinationFolder", "/Game/Content/Props" },
        { "Preset", FStringView(PresetPath) }, { "Settings", R"({"bImportMaterials": false})" } }));
    EXPECT_EQ(FString(Resolved["Importer"].AsString()), "CGLTFImporter");
    const FString Changed(Resolved["Changed"].AsString());
    EXPECT_NE(Changed.Find("\"Scale\":4"), Constants::kIndexNone) << *Changed;
    EXPECT_NE(Changed.Find("bImportMaterials"), Constants::kIndexNone) << *Changed;
    EXPECT_TRUE(Algo::AnyOf(Resolved["Presets"].AsArray(), [&](const FJsonValue& Path) { return FString(Path.AsString()).Find(*("P_" + Name)) != Constants::kIndexNone; }));
    EXPECT_TRUE(Algo::AnyOf(Resolved["Processors"].AsArray(), [](const FJsonValue& Processor) { return FString(Processor.AsString()).Find("*_noimp") != Constants::kIndexNone; }));

    ExpectRefused("assets.save_import_preset", FStringView(Arguments({ { "Path", FStringView(PresetPath) }, { "Importer", "gltf" }, { "Settings", R"({"Group": "UI"})" } })),
        "'Group' is not a setting of CGLTFImporter");

    const FString TexturePresetPath = "/Game/Content/Props/P_" + Name + "_Texture";
    const FJsonValue TexturePreset = Succeed("assets.save_import_preset", Arguments({ { "Path", FStringView(TexturePresetPath) }, { "Importer", "png" }, { "Settings", R"({"Group": "UI"})" } }));
    Created.Add(FAssetRegistry::Get().GetAssetByPath(TexturePreset["Path"].AsString())->AssetGUID);
    ExpectRefused("assets.import", FStringView(Arguments({ { "Source", FStringView(WriteTwoProps()) }, { "DestinationFolder", "/Game/Content/Props" },
        { "Preset", FStringView(TexturePresetPath) } })), "not for CGLTFImporter");
}

TEST_F(MCPAssetToolsTest, SetImportRulesRefusesARuleWithoutAPreset)
{
    ExpectRefused("assets.set_import_rules", R"({"Rules": [{"Name": "Creatures", "DestinationPattern": "/Game/Content/Creatures/*"}]})", "Rule 'Creatures'");
}
