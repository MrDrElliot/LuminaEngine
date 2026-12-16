#include "RuntimePCH.h"
#include "MaterialOverrideSlots.h"

#include "Material.h"
#include "MaterialInterface.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Containers/HashPrimitives.h"
#include "Renderer/MaterialManager.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RenderRelease.h"

namespace Lumina
{
    namespace
    {
        // Every value is hashed, since which one counts depends on the material and a recompile can change it.
        uint64 HashOverride(uint64 Hash, const SMaterialParameterOverride& Override)
        {
            Hash = Containers::CombineHash(Hash, GetTypeHash(Override.ParameterName));
            Hash = Containers::CombineHash(Hash, Override.bEnabled ? 1u : 0u);
            Hash = Containers::CombineHash(Hash, Containers::HashBytes(&Override.Scalar, sizeof(float)));
            Hash = Containers::CombineHash(Hash, Containers::HashBytes(&Override.Vector, sizeof(FVector4)));
            return Containers::CombineHash(Hash, (uint64)(uintptr_t)Override.Texture.Get());
        }

        uint64 MakeKey(const CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides)
        {
            uint64 Key = Containers::CombineHash(0x6d6f766572726964ull, (uint64)(uintptr_t)Base);
            for (const SMaterialParameterOverride& Override : Overrides)
            {
                Key = HashOverride(Key, Override);
            }
            return Key;
        }

        bool SameOverrides(TSpan<const SMaterialParameterOverride> A, TSpan<const SMaterialParameterOverride> B)
        {
            if (A.Num() != B.Num())
            {
                return false;
            }
            for (int32 i = 0; i < A.Num(); ++i)
            {
                if (!(A[i] == B[i]))
                {
                    return false;
                }
            }
            return true;
        }
    }

    void SMaterialParameterOverride::SeedFrom(const SMaterialParameter& Param, const FMaterialUniforms& Defaults, CTexture* DefaultTexture)
    {
        switch (Param.Type)
        {
        case EMaterialParameterType::Scalar:
            Scalar = Param.Index < MAX_SCALARS ? Defaults.Scalars[Param.Index] : Param.ScalarDefault;
            break;
        case EMaterialParameterType::Vector:
            Vector = Param.Index < MAX_VECTORS ? Defaults.Vectors[Param.Index] : Param.VectorDefault;
            break;
        case EMaterialParameterType::Texture:
            Texture = DefaultTexture;
            break;
        }
    }

    SMaterialSlotParameter* SMaterialParameters::Find(const FName& Name, int32 Slot)
    {
        for (SMaterialSlotParameter& Entry : Entries)
        {
            if (Entry.Slot == Slot && Entry.Parameter.ParameterName == Name)
            {
                return &Entry;
            }
        }
        return nullptr;
    }

    const SMaterialSlotParameter* SMaterialParameters::Find(const FName& Name, int32 Slot) const
    {
        return const_cast<SMaterialParameters*>(this)->Find(Name, Slot);
    }

    namespace
    {
        SMaterialParameterOverride& FindOrAdd(SMaterialParameters& Parameters, const FName& Name, int32 Slot)
        {
            if (SMaterialSlotParameter* Found = Parameters.Find(Name, Slot))
            {
                Found->Parameter.bEnabled = true;
                return Found->Parameter;
            }

            SMaterialSlotParameter& Entry = Parameters.Entries.EmplaceGetRef();
            Entry.Slot                    = Slot;
            Entry.Parameter.ParameterName = Name;
            return Entry.Parameter;
        }
    }

    void SMaterialParameters::SetScalar(const FName& Name, float Value, int32 Slot)
    {
        FindOrAdd(*this, Name, Slot).Scalar = Value;
    }

    void SMaterialParameters::SetVector(const FName& Name, const FVector4& Value, int32 Slot)
    {
        FindOrAdd(*this, Name, Slot).Vector = Value;
    }

    void SMaterialParameters::SetTexture(const FName& Name, CTexture* Texture, int32 Slot)
    {
        FindOrAdd(*this, Name, Slot).Texture = Texture;
    }

    bool SMaterialParameters::Remove(const FName& Name, int32 Slot)
    {
        const int32 Before = Entries.Num();
        Entries.RemoveAll([&](const SMaterialSlotParameter& Entry) { return Entry.Slot == Slot && Entry.Parameter.ParameterName == Name; });
        return Entries.Num() != Before;
    }

    uint64 SMaterialParameters::Hash() const
    {
        if (Entries.IsEmpty())
        {
            return 0u;
        }

        uint64 Value = 0x736c6f7470617261ull;
        for (const SMaterialSlotParameter& Entry : Entries)
        {
            Value = HashOverride(Containers::CombineHash(Value, (uint64)(uint32)Entry.Slot), Entry.Parameter);
        }
        return Value | 1u;
    }

    namespace MaterialParameterOverrides
    {
        void Apply(const SMaterialParameter& Param, const SMaterialParameterOverride& Override, FMaterialUniforms& Uniforms)
        {
            switch (Param.Type)
            {
            case EMaterialParameterType::Scalar:
                if (Param.Index < MAX_SCALARS)
                {
                    Uniforms.Scalars[Param.Index] = Override.Scalar;
                }
                break;

            case EMaterialParameterType::Vector:
                if (Param.Index < MAX_VECTORS)
                {
                    Uniforms.Vectors[Param.Index] = Override.Vector;
                }
                break;

            case EMaterialParameterType::Texture:
                if (Param.Index < MAX_TEXTURES && Override.Texture && Override.Texture->GetResourceID() >= 0)
                {
                    Uniforms.Textures[Param.Index] = (uint32)Override.Texture->GetResourceID();
                }
                break;
            }
        }
    }

    FMaterialOverrideSlots::FHandle& FMaterialOverrideSlots::FHandle::operator=(FHandle&& Other) noexcept
    {
        if (this != &Other)
        {
            Release();
            Entry = Other.Entry;
            Slot  = Other.Slot;
            Other.Forget();
        }
        return *this;
    }

    void FMaterialOverrideSlots::FHandle::Release()
    {
        // Looked up rather than held, so a handle outliving the renderer at shutdown has nothing to call into.
        if (Slot >= 0)
        {
            FRenderManager* RenderManager = TryRender();
            if (FMaterialOverrideSlots* Slots = RenderManager != nullptr ? RenderManager->GetMaterialOverrideSlots() : nullptr)
            {
                Slots->ReleaseEntry(Entry);
            }
        }
        Forget();
    }

    void FMaterialOverrideSlots::BuildUniforms(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides, FMaterialUniforms& Out)
    {
        Out = *Base->GetMaterialUniforms();
        if (const CMaterial* Root = Base->GetMaterial())
        {
            for (const SMaterialParameterOverride& Override : Overrides)
            {
                if (const SMaterialParameter* Param = Override.bEnabled ? Root->FindParameter(Override.ParameterName) : nullptr)
                {
                    MaterialParameterOverrides::Apply(*Param, Override, Out);
                }
            }
        }
    }

    bool FMaterialOverrideSlots::AnyEnabled(TSpan<const SMaterialParameterOverride> Overrides)
    {
        for (const SMaterialParameterOverride& Override : Overrides)
        {
            if (Override.bEnabled)
            {
                return true;
            }
        }
        return false;
    }

    int32 FMaterialOverrideSlots::AcquireEntryLocked(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides)
    {
        const uint64 Key = MakeKey(Base, Overrides);
        if (const uint32* Found = EntryByKey.Find(Key))
        {
            FEntry& Entry = Entries[(int32)*Found];
            if (Entry.Base.Get() == Base && SameOverrides(Entry.Overrides, Overrides))
            {
                ++Entry.RefCount;
                return (int32)*Found;
            }
        }

        FMaterialUniforms Uniforms;
        BuildUniforms(Base, Overrides, Uniforms);

        const int32 Slot = Render().GetMaterialManager().AllocateSlot(Uniforms);
        if (Slot < 0)
        {
            return -1;
        }

        uint32 Index;
        if (!FreeEntries.IsEmpty())
        {
            Index = FreeEntries.Last();
            FreeEntries.Pop();
        }
        else
        {
            Index = (uint32)Entries.Num();
            Entries.EmplaceGetRef();
        }

        FEntry& Entry      = Entries[(int32)Index];
        Entry.Base         = Base;
        Entry.Overrides    = TVector<SMaterialParameterOverride>(Overrides.GetData(), Overrides.Num());
        Entry.Key          = Key;
        Entry.TextureResidency = TextureResidencyOf(Overrides);
        Entry.BaseRevision = Base->GetUniformRevision();
        Entry.RefCount     = 1u;
        Entry.Slot         = Slot;
        Entry.BaseSlot     = Base->GetMaterialIndex();

        // A colliding key keeps its first entry, and the newcomer simply never shares.
        EntryByKey.TryAdd(Key, Index);
        return (int32)Index;
    }

    uint64 FMaterialOverrideSlots::TextureResidencyOf(TSpan<const SMaterialParameterOverride> Overrides)
    {
        uint64 Residency = 0;
        for (const SMaterialParameterOverride& Override : Overrides)
        {
            if (Override.bEnabled && Override.Texture)
            {
                Residency = Containers::CombineHash(Residency, (uint64)(int64)Override.Texture->GetResourceID()) | 1u;
            }
        }
        return Residency;
    }

    FMaterialOverrideSlots::FHandle FMaterialOverrideSlots::Acquire(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides)
    {
        FHandle Handle;
        if (!IsValid(Base) || !AnyEnabled(Overrides) || Base->GetMaterialIndex() < 0)
        {
            return Handle;
        }

        FScopeLock Lock(Mutex);
        const int32 Index = AcquireEntryLocked(Base, Overrides);
        if (Index >= 0)
        {
            Handle.Entry = (uint32)Index;
            Handle.Slot  = Entries[Index].Slot;
        }
        return Handle;
    }

    bool FMaterialOverrideSlots::Rewrite(FHandle& Handle, CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides)
    {
        if (!Handle.IsValid() || !IsValid(Base) || !AnyEnabled(Overrides))
        {
            return false;
        }

        FScopeLock Lock(Mutex);
        FEntry& Entry = Entries[(int32)Handle.Entry];
        if (Entry.RefCount != 1u || Entry.bFrameHeld || Entry.Base.Get() != Base)
        {
            return false;
        }

        // Another holder already has these values, so sharing its slot beats keeping a copy.
        const uint64 Key = MakeKey(Base, Overrides);
        if (const uint32* Found = EntryByKey.Find(Key); Found != nullptr && *Found != Handle.Entry)
        {
            return false;
        }

        FMaterialUniforms Uniforms;
        BuildUniforms(Base, Overrides, Uniforms);

        if (const uint32* Found = EntryByKey.Find(Entry.Key); Found != nullptr && *Found == Handle.Entry)
        {
            EntryByKey.Remove(Entry.Key);
        }
        Entry.Overrides    = TVector<SMaterialParameterOverride>(Overrides.GetData(), Overrides.Num());
        Entry.Key          = Key;
        Entry.TextureResidency = TextureResidencyOf(Overrides);
        Entry.BaseRevision = Base->GetUniformRevision();
        EntryByKey.TryAdd(Key, Handle.Entry);

        Render().GetMaterialManager().UpdateMaterialUniforms(&Uniforms, (uint32)Entry.Slot);
        return true;
    }

    void FMaterialOverrideSlots::Assign(FHandle& Handle, CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides)
    {
        if (!Rewrite(Handle, Base, Overrides))
        {
            // Taken before the old one goes, so values another holder shares never drop to zero references in between.
            Handle = Acquire(Base, Overrides);
        }
    }

    int32 FMaterialOverrideSlots::AcquireForFrame(CMaterialInterface* Base, TSpan<const SMaterialParameterOverride> Overrides)
    {
        if (!IsValid(Base) || !AnyEnabled(Overrides) || Base->GetMaterialIndex() < 0)
        {
            return -1;
        }

        FScopeLock Lock(Mutex);
        const int32 Index = AcquireEntryLocked(Base, Overrides);
        if (Index < 0)
        {
            return -1;
        }

        // Every ask takes a reference, so all but the one the frame hold keeps are given straight back.
        FEntry& Entry = Entries[Index];
        Entry.LastFrameUse = FrameCounter;
        if (Entry.bFrameHeld)
        {
            ReleaseEntryLocked((uint32)Index);
        }
        else
        {
            Entry.bFrameHeld = true;
        }
        return Entries[Index].Slot;
    }

    void FMaterialOverrideSlots::ReleaseEntry(uint32 Index)
    {
        FScopeLock Lock(Mutex);
        ReleaseEntryLocked(Index);
    }

    void FMaterialOverrideSlots::ReleaseEntryLocked(uint32 Index)
    {
        FEntry& Entry = Entries[(int32)Index];
        DEBUG_ASSERT(Entry.RefCount != 0u);
        if (--Entry.RefCount != 0u)
        {
            return;
        }

        if (const uint32* Found = EntryByKey.Find(Entry.Key); Found != nullptr && *Found == Index)
        {
            EntryByKey.Remove(Entry.Key);
        }

        // Frames still in flight may read the slot, so it goes the way a destroyed material's does.
        if (Entry.Slot >= 0)
        {
            if (FRenderManager* RenderManager = TryRender())
            {
                RHI::FRenderRelease Release;
                Release.MaterialSlot = Entry.Slot;
                RenderManager->GetReleaseQueue().Post(Release);
            }
        }

        Entry = FEntry{};
        FreeEntries.Add(Index);
    }

    void FMaterialOverrideSlots::Refresh()
    {
        LUMINA_PROFILE_SCOPE();

        FScopeLock Lock(Mutex);
        ++FrameCounter;

        RHI::FMaterialManager& Manager = Render().GetMaterialManager();
        for (int32 i = 0; i < Entries.Num(); ++i)
        {
            FEntry& Entry = Entries[i];
            if (Entry.RefCount == 0u)
            {
                continue;
            }

            if (Entry.bFrameHeld && FrameCounter - Entry.LastFrameUse > kFrameHoldFrames)
            {
                Entry.bFrameHeld = false;
                ReleaseEntryLocked((uint32)i);
                if (Entry.RefCount == 0u)
                {
                    continue;
                }
            }

            // A destroyed base keeps its last values until the draws holding the slot let it go.
            CMaterialInterface* Base = Entry.Base.Get();
            if (Base == nullptr)
            {
                Entry.BaseSlot = -1;
                continue;
            }

            Entry.BaseSlot = Base->GetMaterialIndex();

            // A texture that streams in or is reimported after the slot was packed changes its bindless slot, which the base revision never sees.
            const uint32 Revision  = Base->GetUniformRevision();
            const uint64 Residency = Entry.TextureResidency != 0u ? TextureResidencyOf(Entry.Overrides) : 0u;
            if (Revision == Entry.BaseRevision && Residency == Entry.TextureResidency)
            {
                continue;
            }

            Entry.BaseRevision     = Revision;
            Entry.TextureResidency = Residency;
            FMaterialUniforms Uniforms;
            BuildUniforms(Base, Entry.Overrides, Uniforms);
            Manager.UpdateMaterialUniforms(&Uniforms, (uint32)Entry.Slot);
        }
    }

    uint32 FMaterialOverrideSlots::GetNumSlots() const
    {
        FScopeLock Lock(Mutex);
        return (uint32)(Entries.Num() - FreeEntries.Num());
    }
}
