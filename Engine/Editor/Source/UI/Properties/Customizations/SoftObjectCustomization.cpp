#include "CoreTypeCustomization.h"
#include "imgui.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/Properties/SoftObjectProperty.h"
#include "Paths/Paths.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include <Assets/AssetRegistry/AssetData.h>
#include <Assets/AssetRegistry/AssetRegistry.h>
#include "Containers/Vector.h"
#include <Containers/String.h>
#include <Core/Object/Object.h>
#include <Core/Object/ObjectCore.h>
#include <Core/Object/Package/Package.h>
#include <imgui_internal.h>
#include "Thumbnails/ThumbnailManager.h"
#include "UI/EditorUI.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"
#include <LuminaEditor.h>

namespace Lumina
{
    // Trailing path segment for a compact label ("/Game/Maps/Main" -> "Main").
    static FStringView SoftLeafName(FStringView PathView)
    {
        const int32 Slash = PathView.FindLastOf('/');
        return Slash == Constants::kIndexNone ? PathView : PathView.Mid(Slash + 1);
    }

    EPropertyChangeOp FSoftObjectPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        const FSoftObjectProperty* SoftProperty = static_cast<const FSoftObjectProperty*>(Property->Property);
        const FString CurrentPath = Path.GetPath();
        const FStringView PathView = CurrentPath.View();
        const bool bMissing = !PathView.IsEmpty() && FAssetRegistry::Get().GetAssetByPath(PathView) == nullptr;

        bool bChanged = false;
        if (const AssetPickerFilter::FAssetSlot::FEdit Edit = Slot.Draw(SoftProperty->GetPropertyClass(),
            { SoftLeafName(PathView), PathView, AssetPickerFilter::IsSlotRequired(SoftProperty), bMissing }))
        {
            if (Edit.Picked != nullptr)
            {
                Path.SetPath(FStringView(Edit.Picked->Path));
                bChanged = true;
            }
            else if (Edit.Dropped != nullptr && Edit.Dropped->GetPackage() != nullptr)
            {
                Path.SetPath(FStringView(Edit.Dropped->GetPackage()->GetName().ToString()));
                bChanged = true;
            }
            else if (Edit.bCleared)
            {
                Path.Reset();
                bChanged = true;
            }
        }
        return EditSession.Advance(bChanged);
    }

    void FSoftObjectPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->SetValue(Path);
    }

    void FSoftObjectPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        Property->GetValue(&Path);
    }
}
