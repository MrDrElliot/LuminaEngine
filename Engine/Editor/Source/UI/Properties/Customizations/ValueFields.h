#pragma once

#include "imgui.h"
#include "Containers/Span.h"
#include "Core/Math/Math.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"

// The widgets property values are built from, so every type draws and reports its edits the same way.
namespace Lumina::ValueFields
{
    // What the widget just drawn did to its value this frame, the end of an edit winning over its start.
    NODISCARD EPropertyChangeOp ItemChangeOp();

    // A flat icon as tall as the value beside it, so it sits on the same line as the text.
    bool RowButton(const char* Icon, float Width);

    // A light fill over the field just drawn, as far along as its value sits between its limits.
    void DrawRangeFill(double Fraction);

    struct FAxisFields
    {
        const char*     Format = "%.3f";
        const float*    Min = nullptr;
        const float*    Max = nullptr;
        // One per component, or zero for each without it.
        const float*    ResetTo = nullptr;
        float           Speed = 0.01f;
        // Room left at the end of the line for the caller's own button.
        float           TrailingWidth = 0.0f;
    };

    // One field per component on one line, each led by a colored tag that puts its component back when clicked.
    EPropertyChangeOp DrawAxisFields(const char* Id, TSpan<float> Values, const FAxisFields& Fields, bool& bTagClicked);

    // A tag click is a whole edit by itself, and anything else is what the fields reported.
    NODISCARD EPropertyChangeOp SettleTagClick(FPropertyEditSession& Session, bool bTagClicked, EPropertyChangeOp FieldOp);

    // The degrees a rotation is edited in, held until it turns elsewhere since deriving them again snaps 179 to an equal triple.
    struct FEulerAngles
    {
        FVector3& Track(const FQuat& Rotation);
        // The rotation the edited degrees make.
        FQuat Apply();

        FVector3    Degrees = FVector3(0.0f);
        FQuat       Source = FQuat::Identity();
    };
}
