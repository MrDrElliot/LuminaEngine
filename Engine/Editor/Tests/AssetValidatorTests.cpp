#include <gtest/gtest.h>

#include "ScriptableEditorTestTypes.h"
#include "Assets/AssetTypes/Curve/CurveAsset.h"
#include "Containers/Algorithm.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"

using namespace Lumina;

TEST(AssetValidator, OnlyTheAssetsAValidatorNamesReachIt)
{
    RegisterPendingTypes();
    CPackage* Package = CPackage::CreatePackage("/AssetValidatorTests/Mixed");
    TStrongObjectPtr<CSequence> Unlucky = NewObject<CSequence>(Package, "Unlucky");
    TStrongObjectPtr<CSequence> Fine = NewObject<CSequence>(Package, "Fine");
    TStrongObjectPtr<CCurveAsset> Curve = NewObject<CCurveAsset>(Package, "Curve");
    Unlucky->FrameRate = 13;

    FAssetValidatorSet Validators;
    const TVector<FAssetIssue> Issues = Validators.Check(*Unlucky);
    ASSERT_EQ(Issues.Num(), 2);
    EXPECT_EQ(Issues[0].Severity, EAssetIssueSeverity::Error);
    EXPECT_EQ(Issues[0].Message, "Thirteen frames a second is unlucky.");
    EXPECT_EQ(Issues[1].Severity, EAssetIssueSeverity::Warning);
    EXPECT_EQ(Issues[0].Path, FString(*Package->GetPackagePath()));

    EXPECT_TRUE(Validators.Check(*Fine).IsEmpty()) << "one asset's issues must not carry over to the next";
    EXPECT_TRUE(Validators.Check(*Curve).IsEmpty());
}

TEST(AssetValidator, ACheckedAssetIsLetGo)
{
    RegisterPendingTypes();
    TStrongObjectPtr<CSequence> Sequence = NewObject<CSequence>();
    FAssetValidatorSet Validators;
    const int32 Before = Sequence->GetStrongRefCount();
    (void)Validators.Check(*Sequence);
    EXPECT_EQ(Sequence->GetStrongRefCount(), Before);
}
