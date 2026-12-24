#include "SimulationGrab.h"

#include "World/World.h"

#define USE_IMGUI_API
#include <imgui.h>

namespace Lumina
{
    FVector3 FSimulationGrab::FPull::GetAttachVelocity() const
    {
        return Body.LinearVelocity + Math::Cross(Body.AngularVelocity, AttachPoint - Body.CenterOfMass);
    }

    void FSimulationGrab::FPull::Draw(FWorldDebugInterface* DrawInterface) const
    {
        const FVector4 Color(1.0f, 0.85f, 0.2f, 1.0f);
        DrawInterface->DrawLine(AttachPoint, Target, Color, 2.5f, false);
        DrawInterface->DrawSphere(Target, 0.035f, Color, 2.0f, false);
    }

    bool FSimulationGrab::Update(Physics::IPhysicsScene* Scene, bool bCanStart, float Reach, TFunctionRef<bool(FVector3& Origin, FVector3& Direction)> BuildCursorRay,
                                 TFunctionRef<bool(const SRayResult&)> CanGrab, FPull& OutPull)
    {
        const bool bShiftDown = ImGui::GetIO().KeyShift;
        if (Scene == nullptr || !bShiftDown || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            Release();
        }

        const bool bStarting = !IsActive() && bCanStart && bShiftDown && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        FVector3 Origin;
        FVector3 Direction;
        if (Scene == nullptr || (!IsActive() && !bStarting) || !BuildCursorRay(Origin, Direction))
        {
            return false;
        }

        if (bStarting)
        {
            SRayCastSettings Settings;
            Settings.Start = Origin;
            Settings.End   = Origin + Direction * Reach;

            // A static or kinematic body reports no mass and cannot answer a force.
            const TOptional<SRayResult> Hit = Scene->CastRay(Settings);
            if (Hit.IsSet() && CanGrab(*Hit) && Scene->TryGetTargetState(Hit->Target, OutPull.Body) && OutPull.Body.Mass > 0.0f)
            {
                Held        = Hit->Target;
                Distance    = Math::Length(Hit->Location - Origin);
                LocalOffset = Math::Inverse(OutPull.Body.Rotation) * (Hit->Location - OutPull.Body.Position);
            }
            return false;
        }

        if (!Scene->TryGetTargetState(Held, OutPull.Body) || OutPull.Body.Mass <= 0.0f)
        {
            Release();
            return false;
        }
        OutPull.AttachPoint = OutPull.Body.Position + OutPull.Body.Rotation * LocalOffset;
        OutPull.Target      = Origin + Direction * Distance;
        return true;
    }
}
