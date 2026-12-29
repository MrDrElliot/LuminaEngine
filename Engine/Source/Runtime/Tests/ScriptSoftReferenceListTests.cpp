#include <gtest/gtest.h>

#include "ScriptTestUtil.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectBase.h"
#include "Core/Object/PropertyFlags.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"

namespace LuminaScriptSoftReferenceListTests
{
    using namespace Lumina;

    constexpr const char* kSource = R"(
        using Lumina;
        using LuminaSharp;

        [Reflect]
        public partial struct SoftReferenceListProbe
        {
            [Property] public TVector<TSoftObjectPtr<CTexture>> Textures;
            [Property] public THashMap<int, FSoftObjectPath> AssetsBySlot;
        }
    )";

    class FScriptSoftReferenceListTest : public ScriptTest::FScriptSourceTest {};

    TEST_F(FScriptSoftReferenceListTest, AScriptCanHoldAListOfAssetReferences)
    {
        ASSERT_TRUE(LoadScripts(kSource)) << "a container of asset references compiles";

        CStruct* Probe = ResolveStructByName(FName("SoftReferenceListProbe"));
        ASSERT_NE(Probe, nullptr);

        FProperty* Textures = Probe->GetProperty(FName("Textures"));
        ASSERT_NE(Textures, nullptr);
        ASSERT_EQ(Textures->GetType(), EPropertyTypeFlags::Vector);
        EXPECT_EQ(static_cast<FArrayProperty*>(Textures)->GetInternalProperty()->GetType(), EPropertyTypeFlags::SoftObject);

        FProperty* AssetsBySlot = Probe->GetProperty(FName("AssetsBySlot"));
        ASSERT_NE(AssetsBySlot, nullptr);
        EXPECT_EQ(AssetsBySlot->GetType(), EPropertyTypeFlags::Map);
    }
}
