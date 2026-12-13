using LuminaSharp;

namespace Lumina;

// The physics a system may use beside every other: queries and body reads now, body commands queued for the next step. Every query misses without a physics scene.
public readonly struct SystemPhysics
{
    private readonly SSystemContext Context;

    internal SystemPhysics(SSystemContext Context)
    {
        this.Context = Context;
    }

    public SRayResult Raycast(FVector3 Start, FVector3 End, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => Physics.Scene.Raycast(Context, Start, End, IgnoreEntity ?? FEntity.Null, LayerMask);

    public SRayResult[] RaycastAll(FVector3 Start, FVector3 End, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => Physics.Scene.RaycastAll(Context, Start, End, IgnoreEntity ?? FEntity.Null, LayerMask);

    public SRayResult RaycastEntity(FEntity Entity, FVector3 Start, FVector3 End)
        => Physics.Scene.RaycastEntity(Context, Entity, Start, End);

    public SRayResult ShapeCast(SQueryShape Shape, FVector3 Start, FVector3 End, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => Physics.Scene.ShapeCast(Context, Shape, Start, End, IgnoreEntity ?? FEntity.Null, LayerMask);

    public SRayResult[] ShapeCastAll(SQueryShape Shape, FVector3 Start, FVector3 End, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => Physics.Scene.ShapeCastAll(Context, Shape, Start, End, IgnoreEntity ?? FEntity.Null, LayerMask);

    public SRayResult SphereCast(float Radius, FVector3 Start, FVector3 End, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => ShapeCast(Sphere(Radius), Start, End, IgnoreEntity, LayerMask);

    public SOverlapResult[] Overlap(SQueryShape Shape, FVector3 Center, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => Physics.Scene.Overlap(Context, Shape, Center, IgnoreEntity ?? FEntity.Null, LayerMask);

    public SOverlapResult[] OverlapSphere(FVector3 Center, float Radius, FEntity? IgnoreEntity = null, ECollisionProfiles LayerMask = ECollisionProfiles.All)
        => Overlap(Sphere(Radius), Center, IgnoreEntity, LayerMask);

    public bool IsAwake(FEntity Entity) => Physics.Scene.IsAwake(Context, Entity);

    // Bodies the solver is simulating; one call, rather than IsAwake on every body.
    public int GetAwakeBodyCount() => Physics.Scene.GetAwakeBodyCount(Context);

    public FVector3 GetBodyPosition(FEntity Entity) => Physics.Scene.GetBodyPosition(Context, Entity);

    public FQuat GetBodyRotation(FEntity Entity) => Physics.Scene.GetBodyRotation(Context, Entity);

    public FVector3 GetLinearVelocity(FEntity Entity) => Physics.Scene.GetLinearVelocity(Context, Entity);

    public FVector3 GetAngularVelocity(FEntity Entity) => Physics.Scene.GetAngularVelocity(Context, Entity);

    public FVector3 GetVelocityAtPoint(FEntity Entity, FVector3 Point) => Physics.Scene.GetVelocityAtPoint(Context, Entity, Point);

    public FVector3 GetCenterOfMass(FEntity Entity) => Physics.Scene.GetCenterOfMass(Context, Entity);

    public float GetMass(FEntity Entity) => Physics.Scene.GetMass(Context, Entity);

    public SAABB GetBodyBounds(FEntity Entity) => Physics.Scene.GetBodyBounds(Context, Entity);

    public void AddForce(FEntity Entity, FVector3 Force) => Physics.Scene.AddForce(Context, Entity, Force);

    public void AddImpulse(FEntity Entity, FVector3 Impulse) => Physics.Scene.AddImpulse(Context, Entity, Impulse);

    public void AddTorque(FEntity Entity, FVector3 Torque) => Physics.Scene.AddTorque(Context, Entity, Torque);

    public void AddAngularImpulse(FEntity Entity, FVector3 AngularImpulse) => Physics.Scene.AddAngularImpulse(Context, Entity, AngularImpulse);

    public void AddForceAtPosition(FEntity Entity, FVector3 Force, FVector3 Position) => Physics.Scene.AddForceAtPosition(Context, Entity, Force, Position);

    public void AddImpulseAtPosition(FEntity Entity, FVector3 Impulse, FVector3 Position) => Physics.Scene.AddImpulseAtPosition(Context, Entity, Impulse, Position);

    public void SetLinearVelocity(FEntity Entity, FVector3 Velocity) => Physics.Scene.SetLinearVelocity(Context, Entity, Velocity);

    public void SetAngularVelocity(FEntity Entity, FVector3 Velocity) => Physics.Scene.SetAngularVelocity(Context, Entity, Velocity);

    public void SetGravityFactor(FEntity Entity, float Factor) => Physics.Scene.SetGravityFactor(Context, Entity, Factor);

    private static SQueryShape Sphere(float Radius) => new() { Type = EQueryShapeType.Sphere, Radius = Radius, Rotation = FQuat.Identity };
}
