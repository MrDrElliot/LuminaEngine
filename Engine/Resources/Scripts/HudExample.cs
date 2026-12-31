using System;
using LuminaSharp;
using Lumina;

namespace Lumina.Examples;

// The data four composed <template> widgets show. Put it on an entity beside a UI Page component, which has it on screen.
[Reflect(UIDocument = "/Engine/Resources/Content/UI/Examples/Composition/HudComposed.rml", DataModel = "hud")]
public partial struct HudExample : IComponent<HudExample>
{
    // StatBar reads this and flips its own .low class below 25, with no help from here.
    [Property(Hidden, Bind, NoSerialize)] public int Health = 100;

    [Property(Hidden, Bind, NoSerialize)] public int Speed;

    // Gauge feeds this straight into data-style-transform as a rotate().
    [Property(Hidden, Bind, NoSerialize)] public float SpeedAngle = -120.0f;

    [Property(Hidden, Bind, NoSerialize)] public float SweepAngle;
    [Property(Hidden, Bind, NoSerialize)] public int BlipX = 70;
    [Property(Hidden, Bind, NoSerialize)] public int BlipY = 40;

    // Worked out from the rest, so the page reads them like fields and nobody has to keep them up to date.
    [Property(Bind)] public bool Urgent => Health < 25;
    [Property(Bind)] public string Objective => Urgent ? "Fall back to the relay tower" : "Reach the relay tower";

    public HudExample() { }
}

// Plain assignments. The page compares what it shows once a frame and draws only what changed.
[Reflect]
public sealed partial class HudExampleSystem : CEntitySystem
{
    public TQuery<Write<HudExample>> Huds = new();

    public override void Configure() => RequireUpdate(EUpdateStage.PrePhysics);

    public override void OnUpdate(SSystemContext Context)
    {
        float T = (float)Context.Time;
        Huds.ForEach((FEntity Entity, Write<HudExample> Hud) =>
        {
            ref HudExample Data = ref Hud.Value;
            Data.Health = (int)Mathf.Lerp(12.0f, 100.0f, 0.5f * (1.0f + MathF.Sin(T * 0.35f)));
            Data.Speed = (int)Mathf.Lerp(0.0f, 240.0f, 0.5f * (1.0f + MathF.Sin(T * 0.8f)));

            // The dial sweeps 240 degrees from the 7 o'clock position, rounded so it changes at most once a degree.
            Data.SpeedAngle = MathF.Round(-120.0f + 240.0f * (Data.Speed / 240.0f));

            // Any change relayouts the whole document, so a continuous angle is quantized the same way.
            Data.SweepAngle = MathF.Round((T * 90.0f) % 360.0f);
            Data.BlipX = (int)(50.0f + 32.0f * MathF.Cos(T * 1.1f));
            Data.BlipY = (int)(50.0f + 32.0f * MathF.Sin(T * 1.1f));
        });
    }
}
