#include <gtest/gtest.h>

#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectArray.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Memory/DebugAllocator.h"
#include "Scripting/ScriptableTest.h"

using namespace Lumina;

namespace
{
    CObject* NewTransientTestObject()
    {
        return NewObjectUnowned(CEntityScriptTest::StaticClass(), nullptr, NAME_None, FGuid::New(), OF_Transient);
    }

    // A parent holding the only other reference to its child, the shape a release-then-adopt assign breaks.
    CObjectRefTest* NewParentOwningChild(CObject*& OutChild)
    {
        auto* Parent = NewObjectUnowned<CObjectRefTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        OutChild = NewTransientTestObject();
        Parent->Child = OutChild;
        return Parent;
    }
}

// The shape before the fix, kept so the pinned test above cannot pass vacuously.
TEST(CObjectLifetime, DestroyingAnUnpinnedListFreesAnEntryBeforeItsTurn)
{
    Object::Internal::FScopedStaleReferenceTolerance Tolerance;

    CObject* Child = nullptr;
    CObjectRefTest* Parent = NewParentOwningChild(Child);
    ASSERT_NE(Child, nullptr);

    TWeakObjectPtr<CObject> WeakChild = Child;

    EXPECT_TRUE(Object::Internal::ConditionalDestroy(Parent));
    EXPECT_FALSE(WeakChild.IsValid()) << "releasing the parent already freed the child";

#if LUMINA_DEBUG_ALLOCATOR
    // The call below reads the freed child on purpose, which a page-guarded heap faults on.
    if (Memory::DebugAllocator::GetStats().bPageGuard)
    {
        return;
    }
#endif
    EXPECT_FALSE(Object::Internal::ConditionalDestroy(Child)) << "the child's own turn lands on a freed slot";
}

TEST(CObjectLifetime, ForEachObjectStopsWhenCallbackReturnsFalse)
{
    CObject* Object = NewTransientTestObject();
    int32 Visits = 0;
    ForEachObject([&](CObjectBase*, int32)
    {
        ++Visits;
        return false;
    });
    EXPECT_EQ(Visits, 1);
    Object->DestroyIfUnreferenced();
}

// The import teardown shape, where a later entry holds the only other reference to an earlier one.
TEST(CObjectLifetime, PoppingAPinnedListDestroysEachEntryExactlyOnce)
{
    CObject* Child = nullptr;
    CObjectRefTest* Parent = NewParentOwningChild(Child);
    ASSERT_NE(Child, nullptr);

    TWeakObjectPtr<CObject> WeakChild = Child;
    TWeakObjectPtr<CObject> WeakParent = Parent;

    TVector<TStrongObjectPtr<CObject>> Created;
    Created.Add(Child);
    Created.Add(Parent);

    Created.Pop();
    EXPECT_FALSE(WeakParent.IsValid());
    ASSERT_EQ(Created.Num(), 1);
    EXPECT_TRUE(Created.Last().IsValid())
        << "the child's own pin must outlive the parent that held the other reference to it";
    EXPECT_EQ(Created.Last().Get(), Child);

    Created.Pop();
    Object::Internal::FlushPendingDestroys();
    EXPECT_FALSE(WeakChild.IsValid());
}

// Assigning out of the object being released has to adopt before it drops, or the source is freed mid-read.
TEST(CObjectLifetime, AssigningOutOfTheReleasedObjectKeepsTheNewTarget)
{
    CObject* Child = nullptr;
    TStrongObjectPtr<CObject> Ref = NewParentOwningChild(Child);
    ASSERT_NE(Child, nullptr);

    Ref = static_cast<CObjectRefTest*>(Ref.Get())->Child;

    EXPECT_EQ(Ref.Get(), Child) << "the child must survive the parent that held the only other reference";
    EXPECT_TRUE(Ref.IsValid());
}

TEST(CObjectLifetime, MoveAssigningOutOfTheReleasedObjectKeepsTheNewTarget)
{
    CObject* Child = nullptr;
    TStrongObjectPtr<CObject> Ref = NewParentOwningChild(Child);
    ASSERT_NE(Child, nullptr);

    Ref = Move(static_cast<CObjectRefTest*>(Ref.Get())->Child);

    EXPECT_EQ(Ref.Get(), Child);
    EXPECT_TRUE(Ref.IsValid());
}

TEST(CObjectLifetime, RawAssigningOutOfTheReleasedObjectKeepsTheNewTarget)
{
    CObject* Child = nullptr;
    TStrongObjectPtr<CObject> Ref = NewParentOwningChild(Child);
    ASSERT_NE(Child, nullptr);

    Ref = static_cast<CObjectRefTest*>(Ref.Get())->Child.Get();

    EXPECT_EQ(Ref.Get(), Child);
    EXPECT_TRUE(Ref.IsValid());
}

// Self-assignment still has to leave the reference intact rather than release and re-adopt a dead slot.
TEST(CObjectLifetime, SelfAssignmentLeavesTheReferenceIntact)
{
    CObject* Object = NewTransientTestObject();
    TStrongObjectPtr<CObject> Ref = Object;

    TStrongObjectPtr<CObject>& Alias = Ref;
    Ref = Alias;
    EXPECT_EQ(Ref.Get(), Object);

    Ref = Ref.Get();
    EXPECT_EQ(Ref.Get(), Object) << "assigning a raw pointer the reference already holds must be a no-op";
}

// A strong reference carries its own array entry in one word, so refcounting never reaches through the object.
TEST(CObjectLifetime, AStrongReferenceCarriesItsOwnSlot)
{
    EXPECT_EQ(sizeof(TStrongObjectPtr<CObject>), sizeof(uint64));
}

TEST(CObjectLifetime, AStrongReferenceKeepsItsObjectAlive)
{
    CObject* Object = NewTransientTestObject();
    ASSERT_NE(Object, nullptr);

    TStrongObjectPtr<CObject> Owner(Object);
    EXPECT_EQ(Owner.Get(), Object);
    EXPECT_TRUE(Owner.IsValid());

    {
        TStrongObjectPtr<CObject> Second = Owner;
        EXPECT_EQ(Second.Get(), Object) << "a copy shares the object rather than resurrecting it";
    }

    EXPECT_EQ(Owner.Get(), Object) << "dropping one of two references must not free the object";
}

// The unbalanced release below used to reach ConditionalDestroy with a freed pointer and fault there.
TEST(CObjectLifetime, AStaleStrongReferenceReadsAsNull)
{
    Object::Internal::FScopedStaleReferenceTolerance Tolerance;

    CObject* Doomed = NewTransientTestObject();
    ASSERT_NE(Doomed, nullptr);

    TStrongObjectPtr<CObject> Stale(Doomed);
    ASSERT_EQ(Stale.Get(), Doomed);

    // Stands in for the extra release a lifetime bug elsewhere would perform.
    Object::Internal::ReleaseStrongRef(Doomed);

    EXPECT_EQ(Stale.Get(), nullptr) << "a reference that outlived its object must not hand back freed memory";
    EXPECT_FALSE(Stale.IsValid());
    EXPECT_FALSE(static_cast<bool>(Stale));

    // Stale destructing here logs and drops its release rather than destroying a second time.
}

TEST(CObjectLifetime, ReleasingAStaleReferenceLeavesOtherObjectsAlone)
{
    Object::Internal::FScopedStaleReferenceTolerance Tolerance;

    CObject* Doomed = NewTransientTestObject();
    ASSERT_NE(Doomed, nullptr);

    TStrongObjectPtr<CObject> Stale(Doomed);
    Object::Internal::ReleaseStrongRef(Doomed);

    TStrongObjectPtr<CObject> Bystander(NewTransientTestObject());
    ASSERT_TRUE(Bystander.IsValid());

    EXPECT_EQ(Stale.Get(), nullptr);

    // The real damage was never the read; it was the stale release being charged to another object.
    Stale.Reset();
    EXPECT_TRUE(Bystander.IsValid()) << "releasing a stale reference must not free an unrelated object";
}

// Reuse is delayed so an address-identical allocation cannot land in the slot a stale reference still names.
TEST(CObjectLifetime, AFreedSlotIsNotImmediatelyReissued)
{
    TStrongObjectPtr<CObject> First(NewTransientTestObject());
    ASSERT_TRUE(First.IsValid());
    const int32 FirstIndex = First.GetHandle().Index;

    First.Reset();

    TStrongObjectPtr<CObject> Second(NewTransientTestObject());
    ASSERT_TRUE(Second.IsValid());

    EXPECT_NE(Second.GetHandle().Index, FirstIndex) << "a slot handed straight back defeats the occupant check";
}

TEST(CObjectLifetime, CopyingAStaleReferenceYieldsNull)
{
    Object::Internal::FScopedStaleReferenceTolerance Tolerance;

    CObject* Doomed = NewTransientTestObject();
    ASSERT_NE(Doomed, nullptr);

    TStrongObjectPtr<CObject> Stale(Doomed);
    Object::Internal::ReleaseStrongRef(Doomed);

    TStrongObjectPtr<CObject> Reused(NewTransientTestObject());
    ASSERT_TRUE(Reused.IsValid());

    TStrongObjectPtr<CObject> CopyOfStale = Stale;
    EXPECT_EQ(CopyOfStale.Get(), nullptr) << "copying a stale reference must not claim the new occupant";
    EXPECT_TRUE(Reused.IsValid());
}

TEST(CObjectLifetime, AWeakReferenceOutlivesItsObject)
{
    TWeakObjectPtr<CObject> Weak;
    {
        TStrongObjectPtr<CObject> Owner(NewTransientTestObject());
        ASSERT_TRUE(Owner.IsValid());

        Weak = Owner;
        EXPECT_TRUE(Weak.IsValid());
        EXPECT_EQ(Weak.Get(), Owner.Get());

        TStrongObjectPtr<CObject> Pinned = Weak.Lock();
        EXPECT_EQ(Pinned.Get(), Owner.Get()) << "Lock must adopt the ref the array already took";
    }

    EXPECT_FALSE(Weak.IsValid()) << "the last strong reference going away frees the object";
    EXPECT_EQ(Weak.Get(), nullptr);
    EXPECT_FALSE(Weak.Lock().IsValid());
}

// Pins the claim's reentrancy rather than the OF_DestroyStarted guard, which it passes without.
TEST(CObjectLifetime, OnDestroyIsNotReenteredByADestroyItTriggers)
{
    CDestroyCountTest::DestroyCount = 0;

    auto* Object = NewObjectUnowned<CDestroyCountTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    ASSERT_NE(Object, nullptr);
    Object->bReenterOnDestroy = true;

    Object->DestroyIfUnreferenced();

    EXPECT_EQ(CDestroyCountTest::DestroyCount, 1) << "OnDestroy ran more than once for a single destruction";
}

// A hand-marked object still destroys, because the claim and not the flag is what arbitrates the free.
TEST(CObjectLifetime, MarkingForDestroyDoesNotBlockTheActualDestroy)
{
    CDestroyCountTest::DestroyCount = 0;

    auto* Object = NewObjectUnowned<CDestroyCountTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    ASSERT_NE(Object, nullptr);
    const FObjectHandle Handle = Object::Internal::GetHandleByObject(Object);

    // What DestroyPackage and the failed-cook path do to take an asset out of identity lookups early.
    Object->SetFlag(OF_MarkedDestroy);
    Object->DestroyIfUnreferenced();

    EXPECT_EQ(CDestroyCountTest::DestroyCount, 1) << "a pre-marked object must still be torn down";
    EXPECT_EQ(Object::Internal::ResolveHandle(Handle), nullptr) << "and its slot must be released";
}

// A class with a pure virtual cannot be constructed, so it is abstract with no default object while its subclasses work as usual.
TEST(CObject, APureVirtualMakesAClassAbstract)
{
    CClass* Shape = CAbstractShapeTest::StaticClass();
    EXPECT_TRUE(Shape->IsAbstract());
    EXPECT_FALSE(Shape->CanInstantiate());
    EXPECT_EQ(Shape->GetDefaultObject(), nullptr);
    static_assert(!Concept::IsAConcreteCObject<CAbstractShapeTest>, "NewObject<CAbstractShapeTest>() must not compile");
    EXPECT_EQ(NewObjectUnowned(Shape, nullptr, NAME_None, FGuid::New(), OF_Transient), nullptr);

    CClass* Square = CSquareShapeTest::StaticClass();
    EXPECT_FALSE(Square->IsAbstract());
    EXPECT_TRUE(Square->IsChildOf(Shape));
    ASSERT_NE(Square->GetDefaultObject(), nullptr);

    CAbstractShapeTest* Object = NewObjectUnowned<CSquareShapeTest>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    ASSERT_NE(Object, nullptr);
    EXPECT_FLOAT_EQ(Object->Area(), 18.0f) << "the subclass body runs through the base, with the base's own property default";
}

TEST(CObjectLifetime, RootingHoldsOneReferenceUntilUnrooted)
{
    TStrongObjectPtr<CObject> Owner(NewTransientTestObject());
    ASSERT_TRUE(Owner.IsValid());
    const TWeakObjectPtr<CObject> Watch(Owner);

    Owner->AddToRoot();
    Owner->AddToRoot();
    EXPECT_EQ(Owner->GetStrongRefCount(), 2) << "rooting twice must still hold a single reference";

    Owner.Reset();
    Object::Internal::FlushPendingDestroys();
    ASSERT_TRUE(Watch.IsValid()) << "the root alone must keep the object alive";

    Watch.Get()->RemoveFromRoot();
    Object::Internal::FlushPendingDestroys();
    EXPECT_FALSE(Watch.IsValid()) << "unrooting the last holder must free the object";
}

TEST(CObjectLifetime, OnlyTheChosenQueuedObjectsAreDestroyedEarly)
{
    TStrongObjectPtr<CObject> Chosen(NewTransientTestObject());
    TStrongObjectPtr<CObject> Other(NewTransientTestObject());
    const CObject* const ChosenAddress = Chosen.Get();
    Object::Internal::FlushPendingDestroys();
    const int32 Alive = Object::Internal::GetNumAliveObjects();
    Chosen.Reset();
    Other.Reset();

    Object::Internal::FlushPendingDestroys([ChosenAddress](const CObjectBase* Object) { return Object == ChosenAddress; });
    EXPECT_EQ(Object::Internal::GetNumAliveObjects(), Alive - 1) << "code up the stack may still be using the other one";

    Object::Internal::FlushPendingDestroys();
    EXPECT_EQ(Object::Internal::GetNumAliveObjects(), Alive - 2);
}

TEST(CObjectLifetime, AStrongReferenceSurvivesManySlotGenerations)
{
    TStrongObjectPtr<CObject> Held(NewTransientTestObject());
    ASSERT_TRUE(Held.IsValid());
    const Object::Internal::FCObjectEntry* Entry = Object::Internal::GetEntry(Held.Get());
    ASSERT_NE(Entry, nullptr);

    const uint64 Packed = Object::Internal::PackStrongRef(Entry, 70000);
    EXPECT_EQ(Object::Internal::UnpackStrongRefEntry(Packed), Entry);
    EXPECT_EQ(Object::Internal::UnpackStrongRefGeneration(Packed), Object::Internal::MakeGenerationTag(70000))
        << "a generation past 16 bits must round trip, or a slot reused 65536 times aliases a stale reference";
    EXPECT_NE(Object::Internal::MakeGenerationTag(70000), Object::Internal::MakeGenerationTag(70000 - 65536));
}
