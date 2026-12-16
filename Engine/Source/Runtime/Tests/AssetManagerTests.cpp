#include <gtest/gtest.h>
#include "Assets/AssetManager/AssetManager.h"
#include "Assets/AssetTypes/DataAsset/DataAsset.h"
#include "Containers/Algorithm.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/Package/PackageSaver.h"
#include "Core/Serialization/ProxyArchive.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/CoroutineAssets.h"
#include "TaskSystem/ThreadedCallback.h"
#include "World/World.h"
#include <atomic>
#include <thread>

using namespace Lumina;

namespace
{
    const FObjectImport* FindImport(const TVector<FObjectImport>& Imports, const FGuid& Guid)
    {
        const auto It = Algo::FindIf(Imports, [&](const FObjectImport& Import) { return Import.ObjectGUID == Guid; });
        return It != Imports.end() ? &*It : nullptr;
    }
}

TEST(AssetBundles, TheSaverRecordsEveryBundleThatNamesASoftReference)
{
    TVector<uint8> Bytes;
    FPackageSaver Saver(Bytes, nullptr);
    const FGuid Icon = FGuid::New();
    const FGuid Mesh = FGuid::New();
    const FGuid Plain = FGuid::New();

    const FStringView Outer = Saver.SetSoftReferenceBundles(" Icon , UI");
    Saver.RegisterSoftAssetReference(Icon);
    const FStringView Middle = Saver.SetSoftReferenceBundles("Visual");
    Saver.RegisterSoftAssetReference(Mesh);
    Saver.RegisterSoftAssetReference(Icon);
    Saver.SetSoftReferenceBundles(Middle);
    Saver.SetSoftReferenceBundles(Outer);
    Saver.RegisterSoftAssetReference(Plain);

    TVector<FObjectImport> Imports;
    Saver.PopulateImportTable(Imports);

    const FObjectImport* IconImport = FindImport(Imports, Icon);
    const FObjectImport* MeshImport = FindImport(Imports, Mesh);
    const FObjectImport* PlainImport = FindImport(Imports, Plain);
    ASSERT_NE(IconImport, nullptr);
    ASSERT_NE(MeshImport, nullptr);
    ASSERT_NE(PlainImport, nullptr);

    EXPECT_EQ(IconImport->Bundles, (TVector<FName>{ FName("Icon"), FName("UI"), FName("Visual") })) << "names are trimmed and a repeat is kept once";
    EXPECT_EQ(MeshImport->Bundles, (TVector<FName>{ FName("Visual") }));
    EXPECT_TRUE(PlainImport->Bundles.IsEmpty()) << "restoring the outer scope stops tagging";
}

TEST(AssetBundles, AnImportKeepsItsBundlesThroughASaveAndLoad)
{
    FObjectImport Written(FGuid::New(), EDependencyType::Soft);
    Written.Bundles = { FName("Icon"), FName("Gameplay") };

    TVector<uint8> Bytes;
    FMemoryWriter Writer(Bytes);
    Writer << Written;

    FObjectImport Read;
    FMemoryReader Reader(Bytes);
    Reader << Read;

    EXPECT_EQ(Read.ObjectGUID, Written.ObjectGUID);
    EXPECT_EQ(Read.Type, EDependencyType::Soft);
    EXPECT_EQ(Read.Bundles, Written.Bundles);
}

TEST(AssetBundles, AnImportFromBeforeBundlesReadsWithNone)
{
    FObjectImport Written(FGuid::New(), EDependencyType::Soft);
    Written.Bundles = { FName("Icon") };

    TVector<uint8> Bytes;
    FMemoryWriter Writer(Bytes);
    Writer.SetFileVersion((int32)ELuminaEngineVersion::ASSET_BUNDLES - 1);
    Writer << Written;

    FObjectImport Read;
    FMemoryReader Reader(Bytes);
    Reader.SetFileVersion((int32)ELuminaEngineVersion::ASSET_BUNDLES - 1);
    Reader << Read;

    EXPECT_EQ(Read.ObjectGUID, Written.ObjectGUID);
    EXPECT_TRUE(Read.Bundles.IsEmpty());
    EXPECT_EQ(Reader.Tell(), (int64)Bytes.Num()) << "an older package has no bundle list to read past";
}

TEST(ProxyArchive, APlainProxyForwardsAnObjectReferenceAndASoftReferenceToTheImportTable)
{
    CDataAsset* Target = NewObjectUnowned<CDataAsset>(CPackage::CreatePackage("/ProxyArchiveTests/Target"), "Target");
    const FGuid SoftGuid = FGuid::New();

    TVector<uint8> Bytes;
    FPackageSaver Saver(Bytes, nullptr);
    FProxyArchive Proxy(Saver);

    CObject* Obj = Target;
    Proxy << Obj;
    Proxy.RegisterSoftAssetReference(SoftGuid);

    TVector<FObjectImport> Imports;
    Saver.PopulateImportTable(Imports);

    const FObjectImport* HardImport = FindImport(Imports, Target->GetGUID());
    const FObjectImport* SoftImport = FindImport(Imports, SoftGuid);
    ASSERT_NE(HardImport, nullptr) << "a proxy that drops CObject*& loses the import entirely";
    ASSERT_NE(SoftImport, nullptr) << "a proxy that drops RegisterSoftAssetReference loses the soft edge";
    EXPECT_EQ(HardImport->Type, EDependencyType::Hard);
    EXPECT_EQ(SoftImport->Type, EDependencyType::Soft);
}

// An editor graph's node pointing at a material function must not drag that function into a game load or a cook.
TEST(EditorOnlyReferences, AnImportOnlyEditorStateReachesIsTypedEditorOnly)
{
    CPackage* Targets = CPackage::CreatePackage("/EditorOnlyReferenceTests/Targets");
    CDataAsset* NodeOnly = NewObjectUnowned<CDataAsset>(Targets, "NodeOnly");
    CDataAsset* Both     = NewObjectUnowned<CDataAsset>(Targets, "Both");
    CDataAsset* Runtime  = NewObjectUnowned<CDataAsset>(Targets, "Runtime");
    CDataAsset* Texture  = NewObjectUnowned<CDataAsset>(Targets, "Texture");
    const FGuid EditorSoft = FGuid::New();
    const FGuid SharedSoft = FGuid::New();

    TVector<uint8> Bytes;
    FPackageSaver Saver(Bytes, nullptr);
    FProxyArchive Proxy(Saver);
    CObject* Obj = nullptr;

    EXPECT_FALSE(Proxy.SetEditorOnlyReferences(true));
    Obj = NodeOnly; Proxy << Obj;
    Obj = Both;     Proxy << Obj;
    Obj = Texture;  Proxy << Obj;
    Proxy.RegisterSoftAssetReference(EditorSoft);
    Proxy.RegisterSoftAssetReference(SharedSoft);
    EXPECT_TRUE(Proxy.SetEditorOnlyReferences(false)) << "the previous setting comes back so a nested scope restores it";
    Obj = Both;     Proxy << Obj;
    Obj = Runtime;  Proxy << Obj;
    Proxy.RegisterSoftAssetReference(SharedSoft);
    Proxy.RegisterSoftAssetReference(Texture->GetGUID());

    TVector<FObjectImport> Imports;
    Saver.PopulateImportTable(Imports);

    EXPECT_EQ(FindImport(Imports, NodeOnly->GetGUID())->Type, EDependencyType::EditorOnly);
    EXPECT_EQ(FindImport(Imports, Both->GetGUID())->Type, EDependencyType::Hard) << "one runtime reference is enough to need it in a game";
    EXPECT_EQ(FindImport(Imports, Runtime->GetGUID())->Type, EDependencyType::Hard);
    EXPECT_EQ(FindImport(Imports, Texture->GetGUID())->Type, EDependencyType::Hard) << "a material's own soft texture list shares the slot its node's pointer took";
    EXPECT_EQ(FindImport(Imports, EditorSoft)->Type, EDependencyType::EditorOnly);
    EXPECT_EQ(FindImport(Imports, SharedSoft)->Type, EDependencyType::Soft);

    EXPECT_TRUE(LoadsWithReferrer(EDependencyType::Hard));
    EXPECT_FALSE(LoadsWithReferrer(EDependencyType::Soft));
    EXPECT_EQ(LoadsWithReferrer(EDependencyType::EditorOnly), USING(WITH_EDITOR) != 0) << "the editor still reads its graphs, a game never does";
}

TEST(AssetHandles, AnObjectStaysExactlyAsLongAsAHandleHoldsIt)
{
    CDataAsset* Object = NewObjectUnowned<CDataAsset>();
    const TWeakObjectPtr<CDataAsset> Weak(Object);

    FAssetHandle First = FAssetManager::Get().Load(Object->GetGUID());
    ASSERT_TRUE(First.IsReady()) << "a resident object needs no load";
    EXPECT_EQ(First.Get<CDataAsset>(), Object);
    EXPECT_EQ(First.GetProgress(), 1.0f);

    FAssetHandle Second = FAssetManager::Get().Load(Object->GetGUID());
    FAssetHandle Copy = First;
    First.Reset();
    Copy.Reset();
    EXPECT_TRUE(Weak.IsValid()) << "the second handle still holds it";

    Second.Reset();
    EXPECT_FALSE(Weak.IsValid()) << "the last handle going is the unload";
}

TEST(AssetHandles, OnReadyRunsForWhatIsAlreadyLoaded)
{
    CDataAsset* Object = NewObjectUnowned<CDataAsset>();
    const FAssetHandle Handle = FAssetManager::Get().Load(Object->GetGUID());

    CObject* Seen = nullptr;
    Handle.OnReady([&Seen](const FAssetHandle& Loaded) { Seen = Loaded.Get(); });
    MainThread::ProcessQueue();
    EXPECT_EQ(Seen, Object);
}

TEST(AssetHandles, WhatResolvesToNothingIsAnInvalidHandleWhoseCallbackStillRuns)
{
    const FAssetHandle ByPath = FAssetManager::Get().Load(FStringView("/Game/Content/NoSuchAsset"));
    const FAssetHandle ById = FAssetManager::Get().Load(SAssetId{ FName("NoSuchGroup"), FName("NoSuchAsset") });
    EXPECT_FALSE(ByPath.IsValid());
    EXPECT_FALSE(ById.IsValid());

    bool bCalled = false;
    ByPath.OnReady([&bCalled](const FAssetHandle& Loaded) { bCalled = Loaded.Get() == nullptr; });
    MainThread::ProcessQueue();
    EXPECT_TRUE(bCalled) << "a failure still completes, so an awaiting caller is never left hanging";
}

// Requests from several threads race the drain deciding to stop, so a waiter queued just as it stops must still be loaded.
TEST(AssetHandles, EveryRequestRacingTheDrainCompletes)
{
    constexpr int32 kThreads = 4;
    constexpr int32 kRounds = 200;
    constexpr int32 kShared = 3;
    constexpr double kSecondsThatOnlyCatchAHang = 60.0;

    // Unregistered ids still run through the queue and complete with null, and shared ones make requests join loads in flight.
    TVector<FGuid> Shared;
    for (int32 Index = 0; Index < kShared; ++Index)
    {
        Shared.Add(FGuid::New());
    }

    TVector<FAssetHandle> Handles[kThreads];
    std::atomic<int32> Started { 0 };
    std::thread Workers[kThreads];
    for (int32 Thread = 0; Thread < kThreads; ++Thread)
    {
        Workers[Thread] = std::thread([&, Thread]
        {
            Started.fetch_add(1);
            while (Started.load() < kThreads)
            {
                PlatformTime::YieldThread();
            }
            for (int32 Round = 0; Round < kRounds; ++Round)
            {
                Handles[Thread].Add(FAssetManager::Get().Load(FGuid::New()));
                Handles[Thread].Add(FAssetManager::Get().Load(Shared[Round % kShared]));
            }
        });
    }
    for (std::thread& Worker : Workers)
    {
        Worker.join();
    }

    const double Deadline = PlatformTime::Seconds() + kSecondsThatOnlyCatchAHang;
    for (const TVector<FAssetHandle>& ThreadHandles : Handles)
    {
        for (const FAssetHandle& Handle : ThreadHandles)
        {
            while (!Handle.IsReady() && PlatformTime::Seconds() < Deadline)
            {
                PlatformTime::YieldThread();
            }
            ASSERT_TRUE(Handle.IsReady()) << "a queued waiter was never loaded";
            EXPECT_EQ(Handle.Get(), nullptr);
        }
    }
    MainThread::ProcessQueue();
}

TEST(AssetCoroutines, AResidentObjectLoadsWithoutSuspendingAndStaysWhileHeld)
{
    CDataAsset* Object = NewObjectUnowned<CDataAsset>();
    const TWeakObjectPtr<CDataAsset> Weak(Object);

    TCoroutine<TStrongObjectPtr<CDataAsset>> Load = Coro::LoadObject<CDataAsset>(Object->GetGUID());
    ASSERT_TRUE(Load.IsDone());
    TStrongObjectPtr<CDataAsset> Loaded = Load.GetResult();
    EXPECT_EQ(Loaded.Get(), Object);

    Load = {};
    EXPECT_TRUE(Weak.IsValid()) << "the returned pointer keeps it resident once the load's handle is gone";
    Loaded = nullptr;
    EXPECT_FALSE(Weak.IsValid());
}

TEST(AssetCoroutines, AMissingPathOrTheWrongTypeLoadsNull)
{
    CDataAsset* Object = NewObjectUnowned<CDataAsset>();

    TCoroutine<TStrongObjectPtr<CDataAsset>> Missing = Coro::LoadObject<CDataAsset>(FStringView("/Game/Content/NoSuchAsset"));
    ASSERT_TRUE(Missing.IsDone());
    EXPECT_EQ(Missing.GetResult().Get(), nullptr);

    TCoroutine<TStrongObjectPtr<CWorld>> WrongType = Coro::LoadObject<CWorld>(Object->GetGUID());
    ASSERT_TRUE(WrongType.IsDone());
    EXPECT_EQ(WrongType.GetResult().Get(), nullptr);

    TCoroutine<TStrongObjectPtr<CObject>> NullPath = Coro::LoadObject(FSoftObjectPath());
    ASSERT_TRUE(NullPath.IsDone());
    EXPECT_EQ(NullPath.GetResult().Get(), nullptr);
}

TEST(AssetCoroutines, AParentAwaitsTheLoadedObject)
{
    CDataAsset* Object = NewObjectUnowned<CDataAsset>();

    auto Parent = [](FGuid Asset) -> TCoroutine<CDataAsset*>
    {
        TStrongObjectPtr<CDataAsset> Loaded = co_await Coro::LoadObject<CDataAsset>(Asset);
        FAssetHandle Handle = co_await Coro::Load(Asset);
        co_return Handle.Get<CDataAsset>() == Loaded.Get() ? Loaded.Get() : nullptr;
    };

    TCoroutine<CDataAsset*> Run = Parent(Object->GetGUID());
    ASSERT_TRUE(Run.IsDone());
    EXPECT_EQ(Run.GetResult(), Object);
}
