#pragma once

#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/MaterialTypes.h"
#include "MaterialParameterOverride.generated.h"

namespace Lumina
{
    class CTexture;

    // One parameter value that diverges from the material it is applied over, read as whatever type the material declares the name with.
    REFLECT()
    struct RUNTIME_API SMaterialParameterOverride
    {
        GENERATED_BODY()

        PROPERTY(Editable, Category = "Parameter")
        FName ParameterName;

        // A disabled override keeps its value but shows the parent's instead.
        PROPERTY(Editable, Category = "Parameter")
        bool bEnabled = true;

        PROPERTY(Editable, Category = "Parameter")
        float Scalar = 0.0f;

        PROPERTY(Editable, Category = "Parameter")
        FVector4 Vector = FVector4(0.0f);

        PROPERTY(Editable, Category = "Parameter")
        TStrongObjectPtr<CTexture> Texture;

        // Seeds the value of Param's type from Defaults, so an override starts out drawing what its parent draws.
        void SeedFrom(const SMaterialParameter& Param, const FMaterialUniforms& Defaults, CTexture* DefaultTexture);

        bool operator==(const SMaterialParameterOverride& Other) const
        {
            return ParameterName == Other.ParameterName && bEnabled == Other.bEnabled
                && Scalar == Other.Scalar && Vector == Other.Vector && Texture.Get() == Other.Texture.Get();
        }
    };

    // A parameter a component changes on one of its material slots, drawn without a material instance of its own.
    REFLECT()
    struct RUNTIME_API SMaterialSlotParameter
    {
        GENERATED_BODY()

        // -1 applies it to every slot whose material has the parameter, unless the slot has an entry of its own.
        PROPERTY(Editable, Category = "Parameter")
        int32 Slot = -1;

        PROPERTY(Editable, Category = "Parameter")
        SMaterialParameterOverride Parameter;

        bool operator==(const SMaterialSlotParameter& Other) const { return Slot == Other.Slot && Parameter == Other.Parameter; }
    };

    // The parameter values a component draws its materials with. Its owner exposes GetNumMaterialSlots and GetMaterialForSlot as FUNCTIONs, which the editor reads.
    REFLECT()
    struct RUNTIME_API SMaterialParameters
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        TVector<SMaterialSlotParameter> Entries;

        // Each sets or adds the entry for Name on Slot, keeping the list free of duplicates.
        void SetScalar(const FName& Name, float Value, int32 Slot);
        void SetVector(const FName& Name, const FVector4& Value, int32 Slot);
        void SetTexture(const FName& Name, CTexture* Texture, int32 Slot);

        // Null when Slot has no entry of its own for Name.
        SMaterialSlotParameter* Find(const FName& Name, int32 Slot);
        const SMaterialSlotParameter* Find(const FName& Name, int32 Slot) const;

        // False when nothing was there to remove.
        bool Remove(const FName& Name, int32 Slot);

        // Content hash, zero only for an empty list.
        uint64 Hash() const;

        bool IsEmpty() const { return Entries.IsEmpty(); }

        // The values that reach Slot. A slot's own entry replaces the every-slot one of the same name, even a disabled one, which keeps the material's value there.
        template<typename TOut>
        void CollectForSlot(int32 Slot, TOut& Out) const
        {
            for (const SMaterialSlotParameter& Entry : Entries)
            {
                if (Entry.Slot < 0 ? Find(Entry.Parameter.ParameterName, Slot) == nullptr : Entry.Slot == Slot)
                {
                    Out.Add(Entry.Parameter);
                }
            }
        }

        bool operator==(const SMaterialParameters& Other) const { return Entries == Other.Entries; }
    };
}
