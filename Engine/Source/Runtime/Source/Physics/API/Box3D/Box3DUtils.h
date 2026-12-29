#pragma once

#include <box3d/box3d.h>
#include "Physics/PhysicsTypes.h"
#include "Core/Math/Math.h"
#include "Core/Math/Matrix/MatrixMath.h"

namespace Lumina::Box3DUtils
{
    // Box3D also caps a hull's edges, which a triangulated hull of more vertices than this can exceed, and then it builds nothing.
    inline constexpr int32 MaxBuildableHullVertices = (B3_MAX_HULL_EDGES + 6) / 3;

    FORCEINLINE b3HullData* CreateHull(const b3Vec3* Points, int32 Count)
    {
        return b3CreateHull(Points, Count, MaxBuildableHullVertices);
    }

    // Character proxies sit in a second half of the category bits, so a query for the world alone passes the whole crowd by in the tree.
    inline constexpr uint32 CharacterCategoryShift = 16;
    inline constexpr uint64 CharacterCategoryBits = 0xFFFFull << CharacterCategoryShift;

    FORCEINLINE constexpr uint64 WithCharacters(uint64 LayerBits) { return LayerBits | (LayerBits << CharacterCategoryShift); }

    RUNTIME_API b3Filter MakeShapeFilter(const SCollisionProfile& Profile, int32 GroupIndex = 0, bool bCharacterProxy = false);

    // Shape user data carries the authored profile, since the broad-phase mask is widened for the callback.
    RUNTIME_API void* PackProfileUserData(const SCollisionProfile& Profile, bool bCharacterProxy = false);
    RUNTIME_API bool IsCharacterProxyUserData(void* UserData);

    // Bits above the profile and proxy flag carry a static instance's source index, stored +1 so zero means none.
    inline constexpr uint32 InstanceIndexShift = 33;

    FORCEINLINE void* PackInstanceIndex(void* UserData, int32 InstanceIndex)
    {
        const uint64 Packed = (uint64)reinterpret_cast<uintptr_t>(UserData) | ((uint64)(InstanceIndex + 1) << InstanceIndexShift);
        return reinterpret_cast<void*>((uintptr_t)Packed);
    }

    FORCEINLINE int32 UnpackInstanceIndex(void* UserData)
    {
        return (int32)((uint64)reinterpret_cast<uintptr_t>(UserData) >> InstanceIndexShift) - 1;
    }

    // True when the engine's historical rule applies, where either side accepting is enough.
    RUNTIME_API bool UsesPermissiveCollisionFilter();
    RUNTIME_API b3QueryFilter MakeQueryFilter(const SCollisionProfile& Profile, bool bMeetsCharacters = true);

    FORCEINLINE SCollisionProfile UnpackProfileUserData(void* UserData)
    {
        const uint64 Packed = (uint64)reinterpret_cast<uintptr_t>(UserData);

        SCollisionProfile Profile;
        Profile.Layer = (ECollisionProfiles)(uint16)(Packed & 0xFFFFull);
        Profile.Mask = (ECollisionProfiles)(uint16)((Packed >> 16) & 0xFFFFull);
        return Profile;
    }

    // Inline, since a shape id only means something to the image holding the box3d copy that made it.
    FORCEINLINE bool ShouldProfileCollideWithShape(const SCollisionProfile& Profile, b3ShapeId ShapeId, bool bPermissive)
    {
        // Box3D's mover and ray queries return sensors, which only report overlaps and must never block.
        if (b3Shape_IsSensor(ShapeId))
        {
            return false;
        }

        const SCollisionProfile Other = UnpackProfileUserData(b3Shape_GetUserData(ShapeId));

        // Strict mode already applied the other half of the pair test through the query filter itself.
        return bPermissive ? Profile.ShouldCollide(Other) : (Profile.Mask & Other.Layer) != (ECollisionProfiles)0;
    }

    RUNTIME_API b3BodyType ToBox3DBodyType(EBodyType Type);
    RUNTIME_API EBodyType FromBox3DBodyType(b3BodyType Type);

    // Box3D splits every quad from (x, z + 1) to (x + 1, z) and the renderer from (x, z) to (x + 1, z + 1), so height fields turn a quarter about Y to match.
    inline constexpr b3Quat kHeightFieldGridTurn = { { 0.0f, 0.70710678f, 0.0f }, 0.70710678f };

    // The broadphase never terminates on a non-finite bound and squares extents in float, so bodies past this are refused.
    inline constexpr float MaxSafeCoordinate = 1.0e9f;

    // Written as a negated range test so a NaN component fails it too.
    FORCEINLINE bool IsWithin(const FVector3& Vec, float Limit)
    {
        return Math::Abs(Vec.x) <= Limit && Math::Abs(Vec.y) <= Limit && Math::Abs(Vec.z) <= Limit;
    }

    FORCEINLINE bool IsFiniteVector(const FVector3& Vec)
    {
        return IsWithin(Vec, FLT_MAX);
    }

    FORCEINLINE bool IsSafePose(const FVector3& Position, const FQuat& Rotation)
    {
        return IsWithin(Position, MaxSafeCoordinate) && IsWithin(FVector3(Rotation.x, Rotation.y, Rotation.z), 2.0f) && Math::Abs(Rotation.w) <= 2.0f;
    }

    FORCEINLINE b3Vec3 ToB3Vec3(const FVector3& Vec)
    {
        return b3Vec3{ Vec.x, Vec.y, Vec.z };
    }

    FORCEINLINE FVector3 FromB3Vec3(const b3Vec3& Vec)
    {
        return FVector3(Vec.x, Vec.y, Vec.z);
    }

    FORCEINLINE b3Quat ToB3Quat(const FQuat& Quat)
    {
        return b3Quat{ b3Vec3{ Quat.x, Quat.y, Quat.z }, Quat.w };
    }

    FORCEINLINE FQuat FromB3Quat(const b3Quat& Quat)
    {
        return FQuat(Quat.s, Quat.v.x, Quat.v.y, Quat.v.z);
    }

    FORCEINLINE b3Transform ToB3Transform(const FVector3& Position, const FQuat& Rotation)
    {
        return b3Transform{ ToB3Vec3(Position), ToB3Quat(Rotation) };
    }

    RUNTIME_API b3Transform ToB3Transform(const FMatrix4& Mat);

    FORCEINLINE b3HexColor ToB3Color(const FVector4& Color)
    {
        const uint32 R = (uint32)Math::Clamp(Color.r * 255.0f, 0.0f, 255.0f);
        const uint32 G = (uint32)Math::Clamp(Color.g * 255.0f, 0.0f, 255.0f);
        const uint32 B = (uint32)Math::Clamp(Color.b * 255.0f, 0.0f, 255.0f);
        return (b3HexColor)((R << 16) | (G << 8) | B);
    }

    FORCEINLINE FVector4 FromB3Color(b3HexColor Color)
    {
        const uint32 Value = (uint32)Color;
        return FVector4(((Value >> 16) & 0xFF) / 255.0f, ((Value >> 8) & 0xFF) / 255.0f, (Value & 0xFF) / 255.0f, 1.0f);
    }
}
