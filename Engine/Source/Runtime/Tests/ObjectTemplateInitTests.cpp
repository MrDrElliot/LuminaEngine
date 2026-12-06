#include <gtest/gtest.h>

#include "Containers/Name.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/Package/Package.h"
#include "Scripting/ScriptableTest.h"

using namespace Lumina;

namespace
{
    // Every test here edits a shared CDO, so each one puts it back or the next reads the leftovers.
    template<typename T, typename TValue>
    class TScopedDefault
    {
    public:

        TScopedDefault(TValue T::* InMember, TValue NewValue)
            : Member(InMember)
            , Previous(GetMutableDefault<T>()->*InMember)
        {
            GetMutableDefault<T>()->*Member = Move(NewValue);
        }

        ~TScopedDefault()
        {
            GetMutableDefault<T>()->*Member = Move(Previous);
        }

        LE_NO_COPYMOVE(TScopedDefault);

    private:

        TValue T::* Member;
        TValue      Previous;
    };

    CScriptableTest* NewTransientScriptable()
    {
        return NewObjectUnowned<CScriptableTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    }
}

TEST(ObjectTemplateInit, NewObjectTakesScalarDefaultsFromTheCDO)
{
    const float Constructed = NewTransientScriptable()->NativeValue;
    ASSERT_FLOAT_EQ(Constructed, 1.5f) << "the fixture's C++ initializer changed; the rest of this test is meaningless";

    TScopedDefault<CScriptableTest, float> Default(&CScriptableTest::NativeValue, 42.0f);

    EXPECT_FLOAT_EQ(NewTransientScriptable()->NativeValue, 42.0f)
        << "a new object ignored the value its class declares as the default";
}

TEST(ObjectTemplateInit, NewObjectTakesContainerDefaultsFromTheCDO)
{
    TVector<FName> Seeded;
    Seeded.Emplace("Alpha");
    Seeded.Emplace("Beta");

    TScopedDefault<CEntityScriptTest, TVector<FName>> Default(&CEntityScriptTest::Values, Seeded);

    TStrongObjectPtr<CEntityScriptTest> Fresh = NewObject<CEntityScriptTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);

    ASSERT_EQ(Fresh->Values.Num(), 2) << "a container default did not reach the new object";
    EXPECT_EQ(Fresh->Values[0], FName("Alpha"));
    EXPECT_EQ(Fresh->Values[1], FName("Beta"));

    // Proves the copy is a real one rather than a shared buffer, which a memcpy of the header would give.
    Fresh->Values.Emplace("Gamma");
    EXPECT_EQ(GetMutableDefault<CEntityScriptTest>()->Values.Num(), 2) << "the new object writes through to the CDO";
}

TEST(ObjectTemplateInit, AnExplicitTemplateBeatsTheCDO)
{
    TScopedDefault<CScriptableTest, float> Default(&CScriptableTest::NativeValue, 42.0f);

    CScriptableTest* Archetype = NewTransientScriptable();
    Archetype->NativeValue = 7.0f;

    TStrongObjectPtr<CScriptableTest> Fresh = NewObjectFromTemplate<CScriptableTest>(Archetype, nullptr, NAME_None, FGuid::New(), OF_Transient);

    ASSERT_NE(Fresh, nullptr);
    EXPECT_FLOAT_EQ(Fresh->NativeValue, 7.0f) << "the explicit template was ignored in favor of the CDO";
}

TEST(ObjectTemplateInit, TheCDOItselfKeepsItsConstructorValues)
{
    // Discarding forces the next request to build a fresh one, which must not seed from the outgoing copy.
    CClass* Class = CScriptableTest::StaticClass();
    GetMutableDefault<CScriptableTest>()->NativeValue = 42.0f;
    Class->DiscardDefaultObject();

    EXPECT_FLOAT_EQ(GetMutableDefault<CScriptableTest>()->NativeValue, 1.5f)
        << "a rebuilt CDO seeded itself from something other than its own constructor";
}

TEST(ObjectConstruction, AConstructorSeesItsOwnClassNameAndPackage)
{
    CPackage* Package = FindObject<CPackage>("/Types/Engine");
    ASSERT_NE(Package, nullptr) << "no package to construct into, so the assertion below proves nothing";

    TStrongObjectPtr<CConstructorIdentityTest> Object = NewObject<CConstructorIdentityTest>(
        Package, FName("IdentityProbe"), FGuid::New(), OF_Transient);

    ASSERT_NE(Object, nullptr);
    EXPECT_EQ(Object->SeenClass, CConstructorIdentityTest::StaticClass()) << "GetClass was null inside the constructor";
    EXPECT_EQ(Object->SeenName, FName("IdentityProbe")) << "GetName was unset inside the constructor";
    EXPECT_EQ(Object->SeenPackage, Package) << "GetPackage was null inside the constructor";
}

int32 CountDefaultObjectsOf(const CClass* Class)
{
    int32 Found = 0;
    for (TObjectIterator<CObject> It; It; ++It)
    {
        const CObject* Candidate = *It;
        if (Candidate->HasAnyFlag(OF_DefaultObject) && Candidate->GetClass() == Class)
        {
            ++Found;
        }
    }
    return Found;
}

// Without the in-progress guard this recurses into CreateDefaultObject until the stack runs out.
TEST(ObjectDefaults, AConstructorAskingForItsOwnDefaultObjectGetsNothingRatherThanASecondOne)
{
    CClass* Class = CSelfDefaultTest::StaticClass();

    CSelfDefaultTest::bAskForOwnDefault = true;
    Class->DiscardDefaultObject();

    CObject* Cdo = Class->GetDefaultObject();
    ASSERT_NE(Cdo, nullptr) << "the default object was never built";
    EXPECT_EQ(CountDefaultObjectsOf(Class), 1) << "building one default object left more than one rooted";

    EXPECT_EQ(static_cast<CSelfDefaultTest*>(Cdo)->OwnDefault, nullptr)
        << "the default object's own constructor was handed one mid-build";

    // An ordinary instance runs the same constructor, and by then the default object is finished.
    TStrongObjectPtr<CSelfDefaultTest> Fresh = NewObject<CSelfDefaultTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    ASSERT_NE(Fresh, nullptr);
    EXPECT_EQ(Fresh->OwnDefault, Cdo) << "an instance's constructor could not see the finished default object";
    EXPECT_EQ(CountDefaultObjectsOf(Class), 1) << "constructing an instance built a second default object";

    CSelfDefaultTest::bAskForOwnDefault = false;
}
