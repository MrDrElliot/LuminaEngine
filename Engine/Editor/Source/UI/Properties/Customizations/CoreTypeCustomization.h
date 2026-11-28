#pragma once
#include <string>
#include "imgui.h"
#include "Core/Math/Transform.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Math/Math.h"
#include "Input/Key.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/Widgets/TreeListView.h"
#include "UI/Properties/NamePicker.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "World/ECS/Entity.h"

namespace Lumina::ECS
{
    class FRegistry;
}

namespace Lumina
{

    static bool IsFloatType(ImGuiDataType dt)
    {
        return dt == ImGuiDataType_Float || dt == ImGuiDataType_Double;
    }

    /**
     * Multiplier for a drag widget's step, taken from how fast the cursor is currently moving.
     *
     * ImGui moves a drag value by (pixels moved * speed), so a single fixed speed has to serve both
     * "nudge this by 0.01" and "sweep this to 5000" -- and it cannot. Folding the cursor's SPEED into
     * the step lets one widget do both: inch the mouse and the step falls below the base for fine
     * tuning, throw it and the step grows superlinearly enough to cross a large range in one drag.
     *
     * Deliberately NOT applied when the property authored an explicit Delta. That value is a statement
     * about the field's units (a "Density" that means something at 0.0001), and scaling it would make
     * the annotation meaningless.
     *
     * Composes with ImGui's own modifiers, which is the point: Alt still gives a slow precise drag and
     * Shift a fast one, on top of whatever the cursor speed is doing.
     */
    inline float MouseAdaptiveDragScale()
    {
        // Horizontal only -- that is the axis ImGui's drag behavior reads.
        const float Pixels = Math::Abs(ImGui::GetIO().MouseDelta.x);

        // Under the reference speed the drag gets finer than the base, and over it the exponent climbs faster than pixel count.
        constexpr float ReferencePixels = 5.0f;
        constexpr float Exponent        = 1.5f;
        constexpr float MinScale        = 0.05f;   // ~20x finer than the base at a crawl
        constexpr float MaxScale        = 25.0f;   // capped so a flick cannot fling the value to infinity

        return Math::Clamp(Math::Pow(Pixels / ReferencePixels, Exponent), MinScale, MaxScale);
    }

    /**
     * The property's authored Delta, or the supplied fallback. NOT cursor-scaled.
     *
     * This is the step for the +/- buttons on a NoDrag field, where the user is clicking rather than
     * dragging -- there is no cursor speed to read, and letting one leak in would make a button press
     * step by an arbitrary amount depending on how the mouse happened to be moving.
     */
    inline float ResolveBaseStep(const FProperty* Prop, float FallbackSpeed)
    {
        const TOptional<float> Delta = Prop != nullptr ? Prop->GetMetadataNumber<float>("Delta") : TOptional<float>();
        return Delta ? *Delta : FallbackSpeed;
    }

    // Step for a click-drag, scaled by cursor speed unless the property authored a Delta.
    inline float ResolveDragSpeed(const FProperty* Prop, float FallbackSpeed)
    {
        const TOptional<float> Delta = Prop != nullptr ? Prop->GetMetadataNumber<float>("Delta") : TOptional<float>();
        return Delta ? *Delta : FallbackSpeed * MouseAdaptiveDragScale();
    }

    // Default printf format ImGui uses for each scalar type, so a unit suffix keeps natural precision.
    inline const char* DefaultScalarFormat(ImGuiDataType dt)
    {
        switch (dt)
        {
        case ImGuiDataType_Float:
        case ImGuiDataType_Double: return "%.3f";
        case ImGuiDataType_S64:    return "%lld";
        case ImGuiDataType_U64:    return "%llu";
        case ImGuiDataType_U8:
        case ImGuiDataType_U16:
        case ImGuiDataType_U32:    return "%u";
        default:                   return "%d";
        }
    }

    // Printf format with the "Units" metadata appended, or empty so the caller passes nullptr. Percent signs in the unit are escaped.
    inline FString BuildUnitFormat(const FProperty* Prop, const char* BaseFormat)
    {
        if (!Prop->HasMetadata("Units"))
        {
            return FString();
        }

        FString Unit = *Prop->GetMetadata("Units");
        if (Unit.IsEmpty())
        {
            return FString();
        }

        FString Format = BaseFormat;
        Format.Append(" ");
        for (char c : Unit)
        {
            if (c == '%') Format.Append("%%");
            else          Format.AppendChar(c);
        }
        return Format;
    }

    template<typename T, ImGuiDataType_ DT>
    class FNumericPropertyCustomization : public IPropertyTypeCustomization
    {
        using ValueType = T;
        
    public:
        
        static TSharedPtr<FNumericPropertyCustomization> MakeInstance()
        {
            return MakeShared<FNumericPropertyCustomization>();
        }
        
        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override
        {
            FProperty* Prop = Property->Property;
            float Speed = ResolveDragSpeed(Prop, IsFloatType(DT) ? 0.01f : 1.0f);
            
            TOptional<ValueType> MinOpt = Prop->GetMetadataNumber<ValueType>("ClampMin");
            TOptional<ValueType> MaxOpt = Prop->GetMetadataNumber<ValueType>("ClampMax");

            const ValueType* Min = MinOpt ? &MinOpt.GetValue() : nullptr;
            const ValueType* Max = MaxOpt ? &MaxOpt.GetValue() : nullptr;

            const FString UnitFormat = BuildUnitFormat(Prop, DefaultScalarFormat(DT));
            const char* Format = UnitFormat.IsEmpty() ? nullptr : *UnitFormat;

            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
            if (Prop->HasEditorFlag(EPropertyEditorFlags::NoDrag))
            {
                // Type-only entry stepping by the unscaled base, so a button press is always the same amount.
                ValueType Step = static_cast<ValueType>(ResolveBaseStep(Prop, IsFloatType(DT) ? 0.01f : 1.0f));
                ImGuiX::InputScalar("##Value", DT, &DisplayValue, &Step, nullptr, Format);
                if (Min && DisplayValue < *Min)
                {
                    DisplayValue = *Min;
                }
                if (Max && DisplayValue > *Max)
                {
                    DisplayValue = *Max;
                }
            }
            else
            {
                ImGuiX::DragScalar("##Value", DT, &DisplayValue, Speed, Min, Max, Format);
            }
            ImGui::PopItemWidth();

            EPropertyChangeOp Result = EPropertyChangeOp::None;
            if (ImGui::IsItemEdited())
            {
                Result = EPropertyChangeOp::Updated;
            }
            if (ImGui::IsItemActivated())
            {
                Result = EPropertyChangeOp::Started;
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                Result = EPropertyChangeOp::Finished;
            }
        
            return Result;
        }
        
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override
        {
            CachedValue = DisplayValue;
            Property->SetValue(CachedValue);
        }

        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override
        {
            ValueType ActualValue;
            Property->GetValue(&ActualValue);
        
            // Exact for integers, since two int64 values a long way apart are nearly equal as floats.
            bool bChanged;
            if constexpr (std::is_floating_point_v<ValueType>)
            {
                bChanged = !Math::IsNearlyEqual((float)CachedValue, (float)ActualValue, Math::kSmallNumber);
            }
            else
            {
                bChanged = CachedValue != ActualValue;
            }

            if (bChanged)
            {
                CachedValue = DisplayValue = ActualValue;
            }
        }

        ValueType CachedValue;
        ValueType DisplayValue;
        
    };
    
    class FBoolPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FBoolPropertyCustomization> MakeInstance()
        {
            return MakeShared<FBoolPropertyCustomization>();
        }
        
        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override
        {
            ImGuiX::ToggleSwitch("##Value", &bValue);

            EPropertyChangeOp Result = EPropertyChangeOp::None;
            if (ImGui::IsItemEdited())
            {
                Result = EPropertyChangeOp::Updated;
            }
            if (ImGui::IsItemActivated())
            {
                Result = EPropertyChangeOp::Started;
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                Result = EPropertyChangeOp::Finished;
            }
        
            return Result;
        }
        
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override
        {
            Property->SetValue(bValue);
        }

        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override
        {
            Property->GetValue(&bValue);
        }

        bool bValue;
    };
    
    class FDelegatePropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FDelegatePropertyCustomization> MakeInstance()
        {
            return MakeShared<FDelegatePropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override
        {
            const auto* Delegate = static_cast<const FScriptDelegateBase*>(Property->GetValuePtr());
            if (Delegate == nullptr)
            {
                ImGui::TextUnformatted("--");
                return EPropertyChangeOp::None;
            }

            const size_t Managed = Delegate->GetManagedBindingCount();
            const size_t Total = Delegate->GetBindingCount();

            if (Total == 0)
            {
                ImGui::TextDisabled("Unbound");
            }
            else
            {
                ImGuiX::Text(LE_ICON_FLASH " {} bound ({} native, {} script)", Total, (Total - Managed), Managed);
            }
            return EPropertyChangeOp::None;
        }

        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>&) override {}

        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>&) override {}
    };

    class FCObjectPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FCObjectPropertyCustomization> MakeInstance()
        {
            return MakeShared<FCObjectPropertyCustomization>();
        }
        
        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;

        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        bool TryAssign(const FPropertyHandle& Property, CObject* Candidate);

        // Strong, since a freshly loaded pick has no other owner until UpdatePropertyValue writes it.
        TStrongObjectPtr<CObject> Object;

        // Why the last pick was refused, kept until a pick is accepted so the user sees what went wrong.
        FString RefusedMessage;
        ImGuiTextFilter SearchFilter;
        AssetPickerFilter::FAssetsOfClassCache AssetsOfClass;

        // Object edits are one-frame events, so Started and Finished land on consecutive frames to form an undo transaction.
        bool bFinishPending = false;
    };

    // Soft-object asset picker that edits the FSoftObjectPath by string and never loads the asset.
    class FSoftObjectPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FSoftObjectPropertyCustomization> MakeInstance()
        {
            return MakeShared<FSoftObjectPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        FSoftObjectPath Path;
        ImGuiTextFilter SearchFilter;
        AssetPickerFilter::FAssetsOfClassCache AssetsOfClass;
        bool bFinishPending = false;
    };

    // TSubclassOf<T> picker, searchable over every CClass derived from MetaClass and stored as the CClass* at offset 0.
    class FClassPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FClassPropertyCustomization> MakeInstance()
        {
            return MakeShared<FClassPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        CClass* Value = nullptr;
    };

    // TSubStructOf<T> picker: the struct analog of FClassPropertyCustomization.
    class FSubStructPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FSubStructPropertyCustomization> MakeInstance()
        {
            return MakeShared<FSubStructPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        CStruct* Value = nullptr;
    };

    class EDITOR_API FEnumPropertyCustomization : public IPropertyTypeCustomization
    {
    public:
        
        static TSharedPtr<FEnumPropertyCustomization> MakeInstance()
        {
            return MakeShared<FEnumPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        int64 CachedValue = 0;
        FPropertyEditSession EditSession;
    };

    // A component reference is bound at attach rather than authored, so it shows what it names and whether it is bound.
    class FComponentRefPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FComponentRefPropertyCustomization> MakeInstance()
        {
            return MakeShared<FComponentRefPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override {}
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override {}
    };

    // A checkbox per named render layer, read from CRenderLayerSettings.
    class FRenderLayerMaskPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FRenderLayerMaskPropertyCustomization> MakeInstance()
        {
            return MakeShared<FRenderLayerMaskPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        uint32 CachedBits = 0;
        FPropertyEditSession EditSession;
    };

    // Collision layer masks, listing Static, Dynamic and the channels named in the project's collision settings.
    class FCollisionLayersPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FCollisionLayersPropertyCustomization> MakeInstance()
        {
            return MakeShared<FCollisionLayersPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        uint32 CachedBits = 0;
        FPropertyEditSession EditSession;
    };

    class FNamePropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FNamePropertyCustomization> MakeInstance()
        {
            return MakeShared<FNamePropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        FName            CachedValue;
        FName            DisplayValue;
        FNamePickerState PickerState;
    };

    class FStringPropertyCustomization : public IPropertyTypeCustomization
    {
    public:
        
        static TSharedPtr<FStringPropertyCustomization> MakeInstance()
        {
            return MakeShared<FStringPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        FString          CachedValue;
        FString          DisplayValue;
        ImGuiTextFilter  SearchFilter;
        FNamePickerState PickerState;
        TVector<FString> CachedPickerPaths;
    };

    class FVec2PropertyCustomization : public IPropertyTypeCustomization
    {
    public:
        
        static TSharedPtr<FVec2PropertyCustomization> MakeInstance()
        {
            return MakeShared<FVec2PropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        FVector2 CachedValue{};
        FVector2 DisplayValue{};
    };

    class FVec3PropertyCustomization : public IPropertyTypeCustomization
    {
    public:
        
        static TSharedPtr<FVec3PropertyCustomization> MakeInstance()
        {
            return MakeShared<FVec3PropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:
        
        FVector3 CachedValue{};
        FVector3 DisplayValue{};
    };

    class FVec4PropertyCustomization : public IPropertyTypeCustomization
    {
    public:
        
        static TSharedPtr<FVec4PropertyCustomization> MakeInstance()
        {
            return MakeShared<FVec4PropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        FVector4 CachedValue{};
        FVector4 DisplayValue{};
    };

    class FQuatPropertyCustomization : public IPropertyTypeCustomization
    {
    public:
        
        static TSharedPtr<FQuatPropertyCustomization> MakeInstance()
        {
            return MakeShared<FQuatPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        FQuat CachedValue{};
        FQuat DisplayValue{};
    };

    // The click-to-listen field that binds one SKey, shared by the key and shortcut customizations.
    class FKeyCaptureField
    {
    public:

        // True on the frame Value is bound or cleared. A chord field ignores mouse buttons, gamepads and a lone modifier.
        bool Draw(SKey& Value, float Width, bool bChordOnly);
        bool IsCapturing() const { return bCapturing; }
        void Cancel() { bCapturing = false; bArmed = false; }

    private:

        bool bCapturing = false;
        // Skips the frame the activating click landed on, so that click is not itself bound.
        bool bArmed = false;
        // The last bare modifier pressed while capturing, bound by itself if it is released with nothing else pressed.
        EKey PendingModifier = EKey::Num;
    };

    class FKeyPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FKeyPropertyCustomization> MakeInstance()
        {
            return MakeShared<FKeyPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

    private:

        SKey CachedValue;
        SKey DisplayValue;
        FKeyCaptureField Field;

        // A binding is a one-frame discrete edit, Started this frame and Finished the next, so it forms one undo step.
        bool bFinishPending = false;
    };

    class EDITOR_API FTransformPropertyCustomization : public IPropertyTypeCustomization
    {
    public:

        static TSharedPtr<FTransformPropertyCustomization> MakeInstance()
        {
            return MakeShared<FTransformPropertyCustomization>();
        }

        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) override;
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) override;
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) override;

        FTransform CachedValue{};
        FTransform DisplayValue{};

        // Authored euler, kept because re-deriving it from the quaternion snaps 179 to a gimbal-equivalent triple.
        FVector3 EulerDegrees = FVector3(0.0f);
        FQuat EulerRotationSource = FQuat::Identity();

        // Clicking an axis tag resets that component to 0 as a discrete edit, Started on the click frame and Finished the next.
        bool bFinishPending = false;

        // Scale-row lock: edits carry to the other two axes by ratio. Session-only, per widget.
        bool bUniformScale = false;

        // Set while DisplayValue holds an entity's world pose, so the write back converts it to the local the property stores.
        bool bDisplayIsGlobal = false;
        FTransform ShownWorld{};
        const ECS::FRegistry* GlobalRegistry = nullptr;
        ECS::FEntity GlobalEntity = ECS::NullEntity;
    };

}
