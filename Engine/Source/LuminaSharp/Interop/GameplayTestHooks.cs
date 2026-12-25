using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Lumina;

namespace LuminaSharp;

internal static unsafe class GameplayTestHooks
{
    [ManagedExport]
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvStdcall) })]
    public static int Test_GameplayQueries(IntPtr WorldAddress, uint EntityId, uint TargetId, float* Out)
    {
        try
        {
            CWorld World = NativeObjectMarshal.FromHandle<CWorld>(WorldAddress)!;
            FEntity Entity = new(EntityId);
            FEntity Target = new(TargetId);

            Out[0] = World.Perception.GetTimeSinceSensed(Entity, Target);
            Out[1] = World.Perception.GetPerceivedStrength(Entity, Target);
            Out[2] = World.Perception.GetTimeSinceSensed(Target, Entity);

            World.Physics.GetCapsuleSize(Entity, out Out[3], out Out[4]);

            ref SCharacterControllerComponent Controller = ref World.GetComponent<SCharacterControllerComponent>(Entity);
            Controller.SetLook(90.0f, 0.0f);
            Out[5] = Controller.LookForward.X;

            ref SPathFollowComponent Path = ref World.GetComponent<SPathFollowComponent>(Entity);
            Path.SetTargetLocation(new FVector3(0.0f, 0.0f, 4.0f));
            Path.Repath();
            Out[6] = Path.HasTarget() ? 1.0f : 0.0f;
            Out[7] = Path.TargetLocation.Z;

            ref SProjectileComponent Projectile = ref World.GetComponent<SProjectileComponent>(Entity);
            Projectile.Launch(new FVector3(10.0f, 0.0f, 0.0f));
            Out[8] = Projectile.HasHit() ? 1.0f : 0.0f;

            FName[] Sockets = World.Animation.GetSocketNames(Entity);
            Out[9] = Sockets.Length == 1 && Sockets[0] == "Tip" ? 1.0f : 0.0f;

            Out[10] = World.Physics.GetBodyTransform(default, out _, out FQuat Rotation) ? 1.0f : 0.0f;
            Out[11] = Rotation.W;
            return 1;
        }
        catch (Exception Exception)
        {
            Interop.LogException(Exception);
            return 0;
        }
    }
}
