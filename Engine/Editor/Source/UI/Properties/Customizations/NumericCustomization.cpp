#include <string>
#include "CoreTypeCustomization.h"
#include "imgui.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Math/Math.h"

#include "Core/Math/Transform.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "UI/Properties/PropertyEditContexts.h"
#include "World/World.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    namespace
    {
        bool IsSamePose(const FTransform& A, const FTransform& B)
        {
            return Math::IsNearlyEqual(A.GetLocation(), B.GetLocation()) && Math::IsSameRotation(A.GetRotation(), B.GetRotation())
                && Math::IsNearlyEqual(A.GetScale(), B.GetScale());
        }

        // The lines of a transform, in the order they are named and drawn.
        enum class ETransformLine : int32
        {
            Location,
            Rotation,
            Scale,
        };

        // Stands for a line's name where nothing beside the value names it.
        struct FLineIcon
        {
            const char* Icon;
            ImVec4      Color;
            const char* Tooltip;
        };

        // A two-state icon at the end of a line, drawn with the accent color while on.
        struct FLineToggle
        {
            bool*       Value = nullptr;
            const char* OnIcon = "";
            const char* OffIcon = "";
            const char* OnTooltip = "";
            const char* OffTooltip = "";
        };

        void DrawLineToggle(const FLineToggle& Toggle)
        {
            bool& bOn = *Toggle.Value;
            const FString Label = FString(bOn ? Toggle.OnIcon : Toggle.OffIcon) + "###Toggle";
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            // Keeps the vertical padding, or the button sits lower than the fields and makes its line taller than the others.
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
            ImGui::PushStyleColor(ImGuiCol_Text, bOn ? EditorColors::Accent() : EditorColors::TextPrimary());
            const bool bToggled = ImGui::Button(*Label, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
            if (bToggled)
            {
                bOn = !bOn;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("%s", bOn ? Toggle.OnTooltip : Toggle.OffTooltip);
            }
        }

        EPropertyChangeOp DrawTransformLine(const FLineIcon& Look, bool bNamed, FVector3& Values, ValueFields::FAxisFields Fields, bool& bTagClicked, const FLineToggle& Toggle = {})
        {
            const float LineHeight = ImGui::GetFrameHeight();
            const float Spacing = ImGui::GetStyle().ItemInnerSpacing.x;
            ImGui::PushID(Look.Tooltip);
            if (!bNamed)
            {
                ImGui::AlignTextToFramePadding();
                ImGuiX::TextColoredUnformatted(Look.Color, Look.Icon);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("%s", Look.Tooltip);
                }
                ImGui::SameLine(LineHeight + Spacing * 2.0f);
            }

            // Room for the toggle on every line, or the fields of one without it would be wider than the rest.
            Fields.TrailingWidth = LineHeight + Spacing;
            const EPropertyChangeOp Op = ValueFields::DrawAxisFields("##Fields", TSpan<float>(Math::ValuePtr(Values), 3), Fields, bTagClicked);
            if (Toggle.Value != nullptr)
            {
                DrawLineToggle(Toggle);
            }
            ImGui::PopID();
            return Op;
        }

        // Carries the one axis that changed to the other two by ratio, since scale multiplies, and a previous zero has no ratio to carry.
        void KeepUniform(FVector3& Scale, const FVector3& Previous)
        {
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                if (!Math::IsNearlyEqual(Scale[Axis], Previous[Axis]))
                {
                    const float Ratio = Previous[Axis] != 0.0f ? Scale[Axis] / Previous[Axis] : 0.0f;
                    Scale = Ratio != 0.0f ? Previous * Ratio : FVector3(Scale[Axis]);
                    return;
                }
            }
        }
    }

    template<int32 N>
    EPropertyChangeOp TVectorPropertyCustomization<N>::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        const FProperty* Prop = Property->Property;
        float* Values = Math::ValuePtr(DisplayValue);

        if (N >= 3 && Prop->HasEditorFlag(EPropertyEditorFlags::Color))
        {
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            N == 3 ? ImGui::ColorEdit3("##", Values) : ImGui::ColorEdit4("##", Values);
            return ValueFields::ItemChangeOp();
        }

        const TOptional<float> Min = Prop->GetMetadataNumber<float>("ClampMin");
        const TOptional<float> Max = Prop->GetMetadataNumber<float>("ClampMax");
        const FString Format = BuildUnitFormat(Prop, "%.3f");
        if (Prop->HasEditorFlag(EPropertyEditorFlags::NoDrag))
        {
            // An unscaled base, so the plus and minus buttons step the same amount every press.
            float Step = ResolveBaseStep(Prop, 0.01f);
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            ImGuiX::InputScalarN("##", ImGuiDataType_Float, Values, N, &Step, nullptr, *Format);
            for (int32 Axis = 0; Axis < N; ++Axis)
            {
                Values[Axis] = Math::Min(Math::Max(Values[Axis], Min.Get(Values[Axis])), Max.Get(FLT_MAX));
            }
            return ValueFields::ItemChangeOp();
        }

        ValueFields::FAxisFields Fields;
        Fields.Format  = *Format;
        Fields.Min     = Min ? &Min.GetValue() : nullptr;
        Fields.Max     = Max ? &Max.GetValue() : nullptr;
        Fields.ResetTo = static_cast<const float*>(Property->GetDefaultValuePtr());
        Fields.Speed   = ResolveDragSpeed(Prop, 0.01f);
        bool bTagClicked = false;
        const EPropertyChangeOp Op = ValueFields::DrawAxisFields("##", TSpan<float>(Values, N), Fields, bTagClicked);
        return ValueFields::SettleTagClick(EditSession, bTagClicked, Op);
    }

    template<int32 N>
    void TVectorPropertyCustomization<N>::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        CachedValue = DisplayValue;
        Property->SetValue(CachedValue);
    }

    template<int32 N>
    void TVectorPropertyCustomization<N>::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        TVec<float, N> ActualValue;
        Property->GetValue(&ActualValue);
        if (CachedValue != ActualValue)
        {
            CachedValue = DisplayValue = ActualValue;
        }
    }

    template class TVectorPropertyCustomization<2>;
    template class TVectorPropertyCustomization<3>;
    template class TVectorPropertyCustomization<4>;

    EPropertyChangeOp FRotationPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        FVector3& Degrees = Euler.Track(DisplayValue);
        const FVector3 Previous = Degrees;
        ValueFields::FAxisFields Fields;
        Fields.Format = "%.3f\xc2\xb0";
        Fields.Speed  = 0.1f * MouseAdaptiveDragScale();
        bool bTagClicked = false;
        const EPropertyChangeOp Op = ValueFields::DrawAxisFields("##", TSpan<float>(Math::ValuePtr(Degrees), 3), Fields, bTagClicked);
        if (Degrees != Previous)
        {
            DisplayValue = Euler.Apply();
        }
        return ValueFields::SettleTagClick(EditSession, bTagClicked, Op);
    }

    void FRotationPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        CachedValue = DisplayValue;
        Property->SetValue(CachedValue);
    }

    void FRotationPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        FQuat ActualValue;
        Property->GetValue(&ActualValue);
        if (CachedValue != ActualValue)
        {
            CachedValue = DisplayValue = ActualValue;
        }
    }

    TSpan<const FCStringView> FTransformPropertyCustomization::GetLineNames() const
    {
        static constexpr FCStringView Names[] = { "Location", "Rotation", "Scale" };
        return Names;
    }

    bool FTransformPropertyCustomization::LineDiffers(const FPropertyHandle& Property, int32 Line) const
    {
        const FTransform* Value = static_cast<const FTransform*>(Property.GetValuePtr());
        const FTransform* Default = static_cast<const FTransform*>(Property.GetDefaultValuePtr());
        if (Value == nullptr || Default == nullptr)
        {
            return false;
        }
        switch (static_cast<ETransformLine>(Line))
        {
        case ETransformLine::Location: return Value->GetLocation() != Default->GetLocation();
        case ETransformLine::Rotation: return Value->GetRotation() != Default->GetRotation();
        case ETransformLine::Scale:    return Value->GetScale() != Default->GetScale();
        }
        return false;
    }

    void FTransformPropertyCustomization::ResetLine(const FPropertyHandle& Property, int32 Line)
    {
        const FTransform* Default = static_cast<const FTransform*>(Property.GetDefaultValuePtr());
        if (Default == nullptr)
        {
            return;
        }

        FTransform Value;
        Property.GetValue(&Value);
        switch (static_cast<ETransformLine>(Line))
        {
        case ETransformLine::Location: Value.SetLocation(Default->GetLocation()); break;
        case ETransformLine::Rotation: Value.SetRotation(Default->GetRotation()); break;
        case ETransformLine::Scale:    Value.SetScale(Default->GetScale());       break;
        }
        Property.SetValue(Value);
    }

    EPropertyChangeOp FTransformPropertyCustomization::DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args)
    {
        // Only an entity's own STransformComponent has a world pose to show, which its container pointer proves.
        FWorldEditContext* WorldCtx = Args.Context.Get<FWorldEditContext>();
        const ECS::FRegistry* Registry = WorldCtx != nullptr && WorldCtx->World != nullptr && !WorldCtx->Entity.IsNull() ? &WorldCtx->World->GetEntityRegistry() : nullptr;
        const bool bHasWorldPose = Registry != nullptr && Registry->IsValid(WorldCtx->Entity)
            && static_cast<const void*>(Registry->TryGet<STransformComponent>(WorldCtx->Entity)) == Property->ContainerPtr;
        GlobalRegistry = bHasWorldPose ? Registry : nullptr;
        GlobalEntity = bHasWorldPose ? WorldCtx->Entity : ECS::NullEntity;

        const bool bShowGlobal = bHasWorldPose && WorldCtx->bShowGlobalTransform;
        if (bShowGlobal)
        {
            // Refreshed only when the entity moved, so a value being dragged keeps the digits the user sees.
            const FTransform World = ECS::Utils::ComputeWorldTransform(*Registry, GlobalEntity);
            if (!bDisplayIsGlobal || !IsSamePose(World, ShownWorld))
            {
                DisplayValue = ShownWorld = World;
            }
        }
        else if (bDisplayIsGlobal)
        {
            DisplayValue = CachedValue;
        }
        bDisplayIsGlobal = bShowGlobal;

        const FLineToggle SpaceToggle{ bHasWorldPose ? &WorldCtx->bShowGlobalTransform : nullptr, LE_ICON_EARTH, LE_ICON_AXIS_ARROW,
            "World: showing and editing the pose in world space.", "Local: showing and editing the pose relative to the parent." };
        const FLineToggle UniformToggle{ &bUniformScale, LE_ICON_LOCK, LE_ICON_LOCK_OPEN_VARIANT,
            "Uniform: dragging one axis scales the others by the same ratio.", "Non-uniform: each axis is independent." };
        constexpr FLineIcon LocationIcon{ LE_ICON_AXIS_ARROW, ImVec4(0.40f, 0.70f, 1.0f, 1.0f), "Location" };
        constexpr FLineIcon RotationIcon{ LE_ICON_ROTATE_360, ImVec4(0.40f, 1.0f, 0.70f, 1.0f), "Rotation (Euler Angles)" };
        constexpr FLineIcon ScaleIcon{ LE_ICON_ARROW_TOP_RIGHT_BOTTOM_LEFT, ImVec4(1.0f, 0.70f, 0.40f, 1.0f), "Scale (multiplier)" };

        bool bTagClicked = false;
        EPropertyChangeOp FieldOp = EPropertyChangeOp::None;
        const auto Merge = [&FieldOp](EPropertyChangeOp Op) { FieldOp = Op != EPropertyChangeOp::None ? Op : FieldOp; };

        ValueFields::FAxisFields Fields;
        Fields.Format = "%.3f m";
        Fields.Speed  = 0.01f * MouseAdaptiveDragScale();
        // The SIMD transform has no scalar member to point at, so edit scalar buffers and write back.
        FVector3 Translation = DisplayValue.GetLocation();
        Merge(DrawTransformLine(LocationIcon, bLinesNamed, Translation, Fields, bTagClicked, SpaceToggle));
        DisplayValue.SetLocation(Translation);

        Fields.Format = "%.3f\xc2\xb0";
        Fields.Speed  = 0.1f * MouseAdaptiveDragScale();
        FVector3& Degrees = Euler.Track(DisplayValue.GetRotation());
        const FVector3 PreviousDegrees = Degrees;
        Merge(DrawTransformLine(RotationIcon, bLinesNamed, Degrees, Fields, bTagClicked));
        // A typed value lands on the frame the field deactivates, which reports Finished rather than Updated.
        if (Degrees != PreviousDegrees)
        {
            DisplayValue.SetRotation(Euler.Apply());
        }

        constexpr float UnitScale[3] = { 1.0f, 1.0f, 1.0f };
        Fields.Format  = "%.3f\xc3\x97";
        Fields.Speed   = 0.01f * MouseAdaptiveDragScale();
        Fields.ResetTo = UnitScale;
        const FVector3 PreviousScale = DisplayValue.GetScale();
        FVector3 NewScale = PreviousScale;
        bool bScaleTagClicked = false;
        Merge(DrawTransformLine(ScaleIcon, bLinesNamed, NewScale, Fields, bScaleTagClicked, UniformToggle));
        if (bUniformScale && bScaleTagClicked)
        {
            // Locked, a tag puts the whole scale back, since the axes are not independent.
            NewScale = FVector3(1.0f);
        }
        else if (bUniformScale)
        {
            KeepUniform(NewScale, PreviousScale);
        }
        DisplayValue.SetScale(NewScale);

        return ValueFields::SettleTagClick(EditSession, bTagClicked || bScaleTagClicked, FieldOp);
    }

    void FTransformPropertyCustomization::UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property)
    {
        if (bDisplayIsGlobal && GlobalRegistry != nullptr)
        {
            ShownWorld = DisplayValue;
            CachedValue = ECS::Utils::WorldToLocal(*GlobalRegistry, GlobalEntity, DisplayValue);
        }
        else
        {
            CachedValue = DisplayValue;
        }
        Property->SetValue(CachedValue);
    }

    void FTransformPropertyCustomization::HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property)
    {
        FTransform ActualValue;
        Property->GetValue(&ActualValue);

        if (CachedValue != ActualValue)
        {
            CachedValue = DisplayValue = ActualValue;
            bDisplayIsGlobal = false;
        }
    }
}
