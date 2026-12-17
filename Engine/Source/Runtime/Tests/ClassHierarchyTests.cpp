#include <gtest/gtest.h>

#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Scripting/ScriptableTest.h"
#include "ScriptTestUtil.h"

using namespace Lumina;

namespace
{
    TVector<CClass*> SubclassesOf(const CClass* Base)
    {
        TVector<CClass*> Found;
        Base->ForEachSubclass([&Found](CClass* Class) { Found.Add(Class); });
        return Found;
    }
}

TEST(ClassHierarchy, ABaseFindsItsInstantiableSubclassesButNotItself)
{
    RegisterPendingTypes();

    const TVector<CClass*> Found = SubclassesOf(CAbstractShapeTest::StaticClass());
    EXPECT_TRUE(Found.Contains(CSquareShapeTest::StaticClass()));
    EXPECT_FALSE(Found.Contains(CAbstractShapeTest::StaticClass()));
}

TEST(ClassHierarchy, AMintedScriptClassJoinsItsNativeBase)
{
    Scripting::FScriptExportSchema Schema;
    CScriptClass* Minted = ScriptTest::MintWith("ClassHierarchy_Minted", Schema);
    ASSERT_NE(Minted, nullptr);

    EXPECT_TRUE(CScriptableTest::StaticClass()->GetDerivedStructs().Contains(Minted));
    EXPECT_TRUE(SubclassesOf(CScriptableTest::StaticClass()).Contains(Minted));

    bool bVisitedDefault = false;
    ForEachSubclassDefault<CScriptableTest>([&](CScriptableTest& Defaults) { bVisitedDefault |= Defaults.GetClass() == Minted; });
    EXPECT_TRUE(bVisitedDefault);
}

TEST(ClassHierarchy, ChangingASuperMovesTheTypeBetweenDerivedLists)
{
    Scripting::FScriptExportSchema Schema;
    CScriptClass* Minted = ScriptTest::MintWith("ClassHierarchy_Moved", Schema);
    ASSERT_NE(Minted, nullptr);

    CStruct* Original = Minted->GetSuperStruct();
    Minted->SetSuperStruct(CObject::StaticClass());
    EXPECT_FALSE(Original->GetDerivedStructs().Contains(Minted));
    EXPECT_TRUE(CObject::StaticClass()->GetDerivedStructs().Contains(Minted));

    Minted->SetSuperStruct(Original);
    EXPECT_TRUE(Original->GetDerivedStructs().Contains(Minted));
    EXPECT_FALSE(CObject::StaticClass()->GetDerivedStructs().Contains(Minted));
}
