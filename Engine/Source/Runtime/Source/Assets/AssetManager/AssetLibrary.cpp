#include "RuntimePCH.h"
#include "AssetLibrary.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Core/Threading/Thread.h"
#include "TaskSystem/ThreadedCallback.h"

namespace Lumina
{
    namespace
    {
        uint64 Own(FAssetHandle&& Handle)
        {
            return Handle.IsValid() ? reinterpret_cast<uint64>(Memory::New<FAssetHandle>(Move(Handle))) : 0;
        }

        const FAssetHandle* Borrow(uint64 Handle)
        {
            return reinterpret_cast<const FAssetHandle*>(Handle);
        }

        FStringView ViewOf(const FString& Text)
        {
            return FStringView(*Text, Text.Len());
        }
    }

    uint64 Assets::Load(const FString& Path, const FName& Bundle)
    {
        return Own(FAssetManager::Get().Load(ViewOf(Path), Bundle));
    }

    uint64 Assets::LoadByName(const FName& Group, const FName& Name, const FName& Bundle)
    {
        return Own(FAssetManager::Get().Load(SAssetId{ Group, Name }, Bundle));
    }

    uint64 Assets::LoadGroup(const FName& Group, const FName& Bundle)
    {
        return Own(FAssetManager::Get().LoadGroup(Group, Bundle));
    }

    void Assets::Release(uint64 Handle)
    {
        FAssetHandle* Owned = reinterpret_cast<FAssetHandle*>(Handle);
        if (Owned == nullptr)
        {
            return;
        }
        if (Threading::IsMainThread())
        {
            Memory::Delete(Owned);
            return;
        }
        MainThread::Enqueue([Owned]() { Memory::Delete(Owned); });
    }

    bool Assets::IsReady(uint64 Handle)
    {
        return Handle != 0 && Borrow(Handle)->IsReady();
    }

    float Assets::GetProgress(uint64 Handle)
    {
        return Handle != 0 ? Borrow(Handle)->GetProgress() : 0.0f;
    }

    int32 Assets::Num(uint64 Handle)
    {
        return Handle != 0 ? (int32)Borrow(Handle)->Num() : 0;
    }

    uint64 Assets::Get(uint64 Handle, int32 Index, TSubclassOf<CObject> Class)
    {
        CObject* Object = Handle != 0 && Index >= 0 ? Borrow(Handle)->Get((uint32)Index) : nullptr;
        return Object != nullptr && (Class.Get() == nullptr || Object->IsA(Class.Get())) ? reinterpret_cast<uint64>(Object) : 0;
    }

    void Assets::OnReady(uint64 Handle, SScriptCallback Callback)
    {
        if (Handle == 0)
        {
            Scripting::InvokeScriptCallback(Callback, 0);
            return;
        }
        Borrow(Handle)->OnReady([Callback](const FAssetHandle&) { Scripting::InvokeScriptCallback(Callback, 0); });
    }

    TVector<FString> Assets::GetGroupNames(const FName& Group)
    {
        TVector<SAssetId> Members;
        FAssetManager::Get().GetGroup(Group, Members);

        TVector<FString> Names;
        Names.Reserve(Members.Num());
        for (const SAssetId& Member : Members)
        {
            Names.Emplace(*Member.Name);
        }
        return Names;
    }

    uint64 Assets::LoadSynchronous(const FString& Path, TSubclassOf<CObject> Class)
    {
        return reinterpret_cast<uint64>(StaticLoadObject(ViewOf(Path), Class.Get()));
    }

    uint64 Assets::Find(const FString& Path, TSubclassOf<CObject> Class)
    {
        return reinterpret_cast<uint64>(FSoftObjectPath(ViewOf(Path)).Get(Class.Get()));
    }

    bool Assets::Exists(const FString& Path)
    {
        return FAssetRegistry::Get().GetAssetByPath(ViewOf(Path)) != nullptr;
    }
}
