using System;
using LuminaSharp;

namespace Lumina;

// Placement overloads over the native spawns, so a caller passes a location rather than building a transform.
public unsafe partial class CSpawnSubsystem
{
    public FEntity SpawnPrefab(TSoftObjectPtr<CPrefab> Prefab, FVector3 Location, FQuat? Rotation = null, FEntity? Parent = null)
        => SpawnPrefabAt(Prefab, new FTransform(Location, Rotation ?? FQuat.Identity, FVector3.One), Parent ?? FEntity.Null);

    // A full transform, so an authored scale survives the spawn.
    public FEntity SpawnPrefab(TSoftObjectPtr<CPrefab> Prefab, FTransform Transform, FEntity? Parent = null)
        => SpawnPrefabAt(Prefab, Transform, Parent ?? FEntity.Null);

    // SetUp gets the placed root before its scripts run OnAttach or OnReady, so they start with whatever it sets on them.
    public FEntity SpawnPrefab(TSoftObjectPtr<CPrefab> Prefab, FTransform Transform, Action<FEntity> SetUp, FEntity? Parent = null)
        => SpawnPrefabWith(Prefab, Transform, Parent ?? FEntity.Null, SetUp);

    // The same, handing over the root's script of that type. SetUp is skipped when the root carries none.
    public FEntity SpawnPrefab<T>(TSoftObjectPtr<CPrefab> Prefab, FTransform Transform, Action<T> SetUp, FEntity? Parent = null) where T : CEntityScript
        => SpawnPrefabWith(Prefab, Transform, Parent ?? FEntity.Null, ForScript(SetUp));

    // A prefab already loaded, with no path lookup. Null entity if the prefab is null.
    public FEntity SpawnPrefab(CPrefab Prefab) => SpawnLoadedPrefab(Prefab);

    public FEntity SpawnPrefab(CPrefab Prefab, FVector3 Location, FQuat? Rotation = null, FEntity? Parent = null)
        => SpawnLoadedPrefabAt(Prefab, new FTransform(Location, Rotation ?? FQuat.Identity, FVector3.One), Parent ?? FEntity.Null);

    public FEntity SpawnPrefab(CPrefab Prefab, FTransform Transform, FEntity? Parent = null)
        => SpawnLoadedPrefabAt(Prefab, Transform, Parent ?? FEntity.Null);

    public FEntity SpawnPrefab(CPrefab Prefab, FTransform Transform, Action<FEntity> SetUp, FEntity? Parent = null)
        => SpawnLoadedPrefabWith(Prefab, Transform, Parent ?? FEntity.Null, SetUp);

    public FEntity SpawnPrefab<T>(CPrefab Prefab, FTransform Transform, Action<T> SetUp, FEntity? Parent = null) where T : CEntityScript
        => SpawnLoadedPrefabWith(Prefab, Transform, Parent ?? FEntity.Null, ForScript(SetUp));

    private Action<FEntity> ForScript<T>(Action<T> SetUp) where T : CEntityScript => Root =>
    {
        if (World.GetScript<T>(Root) is T Script)
        {
            SetUp(Script);
        }
    };
}
