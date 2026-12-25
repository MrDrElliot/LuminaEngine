#include "RuntimePCH.h"
#include "PropertyCustomizationObject.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "PropertyCustomization.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/PropertySnapshot.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/ClassProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/InstancedStructProperty.h"
#include "Core/Reflection/Type/Properties/MapProperty.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Core/Reflection/Type/Properties/SoftObjectProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Reflection/Type/Properties/SubStructProperty.h"
#include "Scripting/ScriptableObject.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    FName CPropertyCustomization::GetPropertyName() const
    {
        return Property != nullptr ? Property->GetPropertyName() : FName();
    }

    FString CPropertyCustomization::GetPropertyMetadata(const FString& Specifier) const
    {
        return Property != nullptr ? FString(*Property->GetMetadata(FStringView(Specifier))) : FString();
    }

    void CPropertyCustomization::SetDrawnProperty(const FProperty* InProperty, bool bInReadOnly)
    {
        Property = InProperty;
        bReadOnly = bInReadOnly;
    }

    #if USING(WITH_DEV_UI)
    namespace
    {
        FProperty* FindValueProperty(const CClass& Class)
        {
            return Class.GetProperty("Value");
        }

        // The type a reference is limited to, which HasSameValueType leaves out, looking through a container to what it holds.
        const CStruct* ReferenceLimit(const FProperty& Property)
        {
            switch (Property.GetType())
            {
            case EPropertyTypeFlags::Object:         return static_cast<const FObjectProperty&>(Property).GetPropertyClass();
            case EPropertyTypeFlags::SoftObject:     return static_cast<const FSoftObjectProperty&>(Property).GetPropertyClass();
            case EPropertyTypeFlags::Class:          return static_cast<const FClassProperty&>(Property).GetMetaClass();
            case EPropertyTypeFlags::SubStruct:      return static_cast<const FSubStructProperty&>(Property).GetMetaStruct();
            case EPropertyTypeFlags::InstancedStruct: return static_cast<const FInstancedStructProperty&>(Property).GetMetaStruct();
            case EPropertyTypeFlags::Vector:         return ReferenceLimit(*static_cast<const FArrayProperty&>(Property).GetInternalProperty());
            case EPropertyTypeFlags::Optional:       return ReferenceLimit(*static_cast<const FOptionalProperty&>(Property).GetInternalProperty());
            case EPropertyTypeFlags::Map:            return ReferenceLimit(*static_cast<const FMapProperty&>(Property).GetValueProperty());
            default:                                 return nullptr;
            }
        }

        // Draws one value through a CPropertyCustomization, which edits a copy so the panel can commit the change its usual way.
        class FObjectDrawnCustomization final : public IPropertyTypeCustomization
        {
        public:

            FObjectDrawnCustomization(TStrongObjectPtr<CPropertyCustomization> InDrawer, FProperty* InValueProperty)
                : Drawer(Move(InDrawer))
                , ValueProperty(InValueProperty)
                , bFillsRow(Drawer->FillsRow())
            {
            }

            EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Handle, const FPropertyDrawArgs& Args) override
            {
                const bool bReadOnly = Args.bReadOnly || (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
                BeforeDraw.Capture({ ValueProperty }, Drawer.Get());

                ImGui::BeginGroup();
                if (Drawer->GetFault().IsEmpty())
                {
                    Drawer->SetDrawnProperty(Handle->Property, bReadOnly);
                    ImGuiX::DrawGuarded([this] { Drawer->Draw(); });
                }
                if (!Drawer->GetFault().IsEmpty())
                {
                    ImGui::TextWrapped("%s", *Drawer->GetFault());
                }
                ImGui::EndGroup();

                // A change made by a draw that then threw is dropped, since it may be half of an edit.
                const bool bMayEdit = !bReadOnly && Drawer->GetFault().IsEmpty();
                return Session.Advance(bMayEdit && !BeforeDraw.Matches(0, Drawer.Get()), ImGui::IsItemActive());
            }

            void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Handle) override
            {
                if (Handle->Property != nullptr)
                {
                    Handle->ReadValue(Value());
                }
                else if (Handle->ContainerPtr != nullptr)
                {
                    ValueProperty->CopyCompleteValue(Value(), Handle->ContainerPtr);
                }
            }

            void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Handle) override
            {
                if (Handle->Property != nullptr)
                {
                    Handle->WriteValue(Value());
                    return;
                }

                // A whole struct can hold state its properties do not show, so only what was edited goes back.
                for (FProperty* Member : static_cast<FStructProperty*>(ValueProperty)->GetStruct()->GetProperties())
                {
                    if (!Member->Identical_InContainer(Value(), Handle->ContainerPtr))
                    {
                        FPropertyHandle(Handle->ContainerPtr, Member).WriteValue(Member->GetValuePtr<void>(Value()));
                    }
                }
            }

            bool FillsRow() const override { return bFillsRow; }

        private:

            void* Value() const { return ValueProperty->GetValuePtr<void>(static_cast<void*>(Drawer.Get())); }

            TStrongObjectPtr<CPropertyCustomization> Drawer;
            FProperty*                               ValueProperty = nullptr;
            FPropertySnapshot                        BeforeDraw;
            FPropertyEditSession                     Session;
            bool                                     bFillsRow = false;
        };
    }

    FProperty* ObjectCustomization::FindValueFor(const CClass& Class, const FProperty& Property)
    {
        FProperty* Value = FindValueProperty(Class);
        return Value != nullptr && Value->HasSameValueType(&Property) && ReferenceLimit(*Value) == ReferenceLimit(Property) ? Value : nullptr;
    }

    const CField* ObjectCustomization::StructOrEnumOf(const FProperty& Property)
    {
        switch (Property.GetType())
        {
        case EPropertyTypeFlags::Struct: return static_cast<const FStructProperty&>(Property).GetStruct();
        case EPropertyTypeFlags::Enum:   return static_cast<const FEnumProperty&>(Property).GetEnum();
        default:                         return nullptr;
        }
    }

    TSharedPtr<IPropertyTypeCustomization> ObjectCustomization::MakeNamedBy(const FProperty& Property)
    {
        // An element carries what its container declares, and the container is what named the class.
        const FCStringView Name = Property.GetOwnerStruct() != nullptr ? Property.GetMetadata("Customization") : FCStringView();
        if (Name.IsEmpty())
        {
            return nullptr;
        }

        CClass* Class = FScriptableRegistry::ResolveClass(FName(*Name));
        if (Class == nullptr || !Class->IsChildOf<CPropertyCustomization>() || Class->IsAbstract())
        {
            LOG_WARN("Property '{}' names customization '{}', which is not a CPropertyCustomization class that can be created.", Property.GetPropertyName(), *Name);
            return nullptr;
        }

        FProperty* Value = FindValueFor(*Class, Property);
        if (Value == nullptr)
        {
            LOG_WARN("Property '{}' names customization '{}', which has no Value property of the same type.", Property.GetPropertyName(), *Name);
            return nullptr;
        }
        return MakeShared<FObjectDrawnCustomization>(NewObject<CPropertyCustomization>(Class), Value);
    }

    TSharedPtr<IPropertyTypeCustomization> ObjectCustomization::MakeForType(const CField& Type)
    {
        TSharedPtr<IPropertyTypeCustomization> Found;
        CPropertyCustomization::StaticClass()->ForEachSubclass([&](CClass* Class)
        {
            FProperty* Value = Found == nullptr ? FindValueProperty(*Class) : nullptr;
            if (Value == nullptr || StructOrEnumOf(*Value) != &Type)
            {
                return;
            }

            // An instance is asked because a C# override never runs on the default object.
            TStrongObjectPtr<CPropertyCustomization> Drawer = NewObject<CPropertyCustomization>(Class);
            if (Drawer->CustomizesType())
            {
                Found = MakeShared<FObjectDrawnCustomization>(Move(Drawer), Value);
            }
        });
        return Found;
    }
    #endif
}
