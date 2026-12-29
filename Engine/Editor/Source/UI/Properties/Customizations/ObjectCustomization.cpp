#include "CoreTypeCustomization.h"
#include "imgui.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"
#include "Paths/Paths.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/EditorUI.h"
#include "UI/Properties/PropertyTable.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"
#include <Assets/AssetRegistry/AssetData.h>
#include <Assets/AssetRegistry/AssetRegistry.h>
#include "Containers/Vector.h"
#include <Containers/String.h>
#include <Core/Object/Object.h>
#include <Core/Object/ObjectCore.h>
#include <Core/Object/ObjectHandleTyped.h>
#include <Core/Reflection/PropertyCustomization/PropertyCustomization.h>
#include <Core/Templates/Optional.h>
#include <Memory/SmartPtr.h>
#include <imgui_internal.h>
#include <LuminaEditor.h>
#include "Core/Object/Package/Package.h"
#include "Thumbnails/ThumbnailManager.h"

namespace Lumina
{
    EPropertyChangeOp FCObjectPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        const FObjectProperty* ObjectProperty = static_cast<const FObjectProperty*>(Property->Property);
        const CPackage* Package = Object.IsValid() ? Object->GetPackage() : nullptr;
        const FString Name = Object.IsValid() ? Object->GetName().ToString() : FString();
        const FString Path = Package != nullptr ? Package->GetName().ToString() : FString();

        bool bChanged = false;
        if (const AssetPickerFilter::FAssetSlot::FEdit Edit = Slot.Draw(ObjectProperty->GetPropertyClass(), { Name, Path, AssetPickerFilter::IsSlotRequired(ObjectProperty) }))
        {
            if (Edit.bCleared)
            {
                Object.Reset();
                RefusedMessage.Empty();
                bChanged = true;
            }
            else if (CObject* Candidate = Edit.Dropped != nullptr ? Edit.Dropped : LoadObject<CObject>(Edit.Picked->AssetGUID))
            {
                bChanged = TryAssign(*Property, Candidate);
            }
        }

        if (!RefusedMessage.IsEmpty())
        {
            DrawPropertyError(FStringView(*RefusedMessage, RefusedMessage.Len()));
        }
        return EditSession.Advance(bChanged);
    }

    bool FCObjectPropertyCustomization::TryAssign(const FPropertyHandle& Property, CObject* Candidate)
    {
        const TStrongObjectPtr<CObject> Value(Candidate);
        const FString Reason = Property.CheckValue(&Value);
        if (!Reason.IsEmpty())
        {
            RefusedMessage = FString(*Candidate->GetName()) + " cannot be used here. " + Reason;
            return false;
        }
        RefusedMessage.Empty();
        Object = Value;
        return true;
    }

    void FCObjectPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->SetValue(Object);
    }

    void FCObjectPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        TStrongObjectPtr<CObject> Value;
        Property->GetValue(&Value);
        Object = Value;
    }
}
