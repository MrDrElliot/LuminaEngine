#pragma once

#include "Core/Object/ObjectMacros.h"
#include "CharacterControllerComponent.generated.h"


namespace Lumina
{
    REFLECT(Component, Replicated = Once, Category = "Character")
    struct RUNTIME_API SCharacterControllerComponent
    {
        GENERATED_BODY()
        
        FUNCTION()
        void AddMovementInput(const FVector3& Move)
        {
            MoveInput += Move;
        }

        // In world axes rather than relative to the controller's yaw, for AI steering toward a point in the world.
        FUNCTION()
        void AddWorldMovementInput(const FVector3& Move)
        {
            WorldMoveInput += Move;
        }
        
        FUNCTION()
        void AddLookInput(const FVector2& Look)
        {
            LookInput.x += Look.x;
            LookInput.y = Math::Clamp(LookInput.y + Look.y, PitchClamp.x, PitchClamp.y);
        }
        
        FUNCTION()
        void AddPitch(float Degrees)
        {
            LookInput.y = Math::Clamp(LookInput.y + Degrees, PitchClamp.x, PitchClamp.y);
        }
        
        FUNCTION()
        void AddYaw(float Degrees)
        {
            LookInput.x += Degrees;
        }
        
        // Faces an absolute direction in degrees instead of turning from the current one, such as a respawn facing its spawn point.
        FUNCTION()
        void SetLook(float Yaw, float Pitch)
        {
            LookInput = FVector2(Yaw, Math::Clamp(Pitch, PitchClamp.x, PitchClamp.y));
        }

        FUNCTION()
        FVector3 GetLookForward() const
        {
            float Pitch = Math::Radians(-LookInput.y);
            float Yaw   = Math::Radians(LookInput.x);

            return Math::Normalize(FVector3(
                Math::Cos(Pitch) * Math::Sin(Yaw),
                Math::Sin(Pitch),
                Math::Cos(Pitch) * Math::Cos(Yaw)
            ));
        }
        
        FUNCTION()
        FVector3 GetLookRight() const
        {
            float Yaw = Math::Radians(LookInput.x);
        
            return Math::Normalize(FVector3(
                Math::Cos(Yaw),
                0.0f,
                -Math::Sin(Yaw)
            ));
        }
        
        FUNCTION()
        void Jump() { bJumpPressed = true; }

        // Crouches until UnCrouch, with the feet staying where they are. Ignored when the movement component cannot crouch.
        FUNCTION()
        void Crouch() { bWantsToCrouch = true; }

        // Stands back up once there is room above, staying crouched under a low ceiling until it clears.
        FUNCTION()
        void UnCrouch() { bWantsToCrouch = false; }

        // Add a velocity impulse, where override flags replace velocity on that axis instead of adding.
        FUNCTION()
        void Launch(const FVector3& Velocity, bool bOverrideHorizontal, bool bOverrideVertical)
        {
            PendingLaunchVelocity     = Velocity;
            bLaunchOverrideHorizontal = bOverrideHorizontal;
            bLaunchOverrideVertical   = bOverrideVertical;
            bLaunchRequested          = true;
        }

        // Move the character to a world location, since the physics capsule overwrites a plain transform write.
        FUNCTION()
        void TeleportTo(const FVector3& Location)
        {
            PendingTeleportLocation = Location;
            bTeleportRequested      = true;
        }

        /** Accumulated movement input vector, consumed each physics frame. */
        PROPERTY(ReadOnly)
        FVector3 MoveInput;

        PROPERTY(ReadOnly)
        FVector3 WorldMoveInput;

        /** Accumulated look input (X = yaw degrees, Y = pitch degrees). */
        PROPERTY(ReadOnly)
        FVector2 LookInput;

        /** Minimum and maximum pitch angles (degrees) the look input is clamped to. */
        PROPERTY(Editable)
        FVector2 PitchClamp = FVector2(-89.9, 89.9);

        /** True for one frame after Jump() is called; consumed by the movement system. */
        PROPERTY(ReadOnly)
        bool bJumpPressed = false;

        // Held between Crouch and UnCrouch, and copied to the movement component each frame.
        PROPERTY(ReadOnly)
        bool bWantsToCrouch = false;

        // Game-defined bits that ride with each predicted move, so the host reads the owner's held buttons here.
        PROPERTY(Hidden, NoSerialize, Category = "Network")
        uint32 Buttons = 0;

        // Transient Launch and Teleport requests latched into the movement component before the physics step.
        FVector3 PendingLaunchVelocity     = FVector3(0.0f);
        bool      bLaunchRequested          = false;
        bool      bLaunchOverrideHorizontal = false;
        bool      bLaunchOverrideVertical   = false;
        FVector3 PendingTeleportLocation   = FVector3(0.0f);
        bool      bTeleportRequested        = false;
    };
}
