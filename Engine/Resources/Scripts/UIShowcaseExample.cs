using System;
using LuminaSharp;
using Lumina;

namespace Lumina.Examples;

// One row of the data-for list, whose members a page reads as {{ member.Name }}.
[Reflect]
public partial struct PartyMemberExample
{
    [Property] public string Name = "";
    [Property] public string Role = "";
    [Property] public int Health = 100;

    public PartyMemberExample() { }
}

// Everything UI/Examples/Showcase.rml shows. Put it on an entity beside a UI Page component that is Interactive.
[Reflect(UIDocument = "/Engine/Resources/Content/UI/Examples/Showcase.rml", DataModel = "showcase")]
public partial struct UIShowcaseExample : IComponent<UIShowcaseExample>
{
    private static readonly string[] RosterNames = { "Aria", "Bex", "Cyl", "Dax", "Enna", "Fen" };
    private static readonly string[] RosterRoles = { "scout", "medic", "heavy", "engineer" };

    [Property(Hidden, Bind, NoSerialize)] public string Title = "UI Showcase";
    [Property(Hidden, Bind, NoSerialize)] public string Clock = "00:00";
    [Property(Hidden, Bind, NoSerialize)] public int Score;
    [Property(Hidden, Bind, NoSerialize)] public float Ratio = 0.5f;
    [Property(Hidden, Bind, NoSerialize)] public int Health = 100;
    [Property(Hidden, Bind, NoSerialize)] public TVector<PartyMemberExample> Members;

    // A page can write any bound field, which its controls do through data-value and data-checked.
    [Property(Hidden, Bind, NoSerialize)] public string PlayerName = "Commander";
    [Property(Hidden, Bind, NoSerialize)] public string Passphrase = "hunter2";
    [Property(Hidden, Bind, NoSerialize, Change = nameof(OnVolume))] public int Volume = 70;
    [Property(Hidden, Bind, NoSerialize)] public string Quality = "high";
    [Property(Hidden, Bind, NoSerialize)] public bool Fullscreen = true;
    [Property(Hidden, Bind, NoSerialize)] public bool VSync;
    [Property(Hidden, Bind, NoSerialize)] public string Difficulty = "normal";
    [Property(Hidden, Bind, NoSerialize)] public string Notes = "Two-way bound. Type here and the line below follows.";

    // Get-only, so a page can show these but not write them.
    [Property(Bind)] public bool Alerted => Health < 40;
    [Property(Bind)] public string Status => Alerted ? "critical" : "nominal";
    [Property(Bind)] public int MemberCount => Members.Count;

    public UIShowcaseExample() { }

    [Function(Bind)] public void Damage(int Amount) => Health = Math.Max(Health - Amount, 0);
    [Function(Bind)] public void Heal() => Health = 100;

    [Function(Bind)]
    public void AddMember()
    {
        int Index = Members.Count;
        if (Index < RosterNames.Length)
        {
            ref PartyMemberExample Added = ref Members.EmplaceGetRef();
            Added.Name = RosterNames[Index];
            Added.Role = RosterRoles[Index % RosterRoles.Length];
        }
    }

    [Function(Bind)] public void RemoveMember() => Members.Resize(Math.Max(Members.Count - 1, 0));

    // Called from RML as ApplyPreset('low'), whose argument converts to the parameter's type.
    [Function(Bind)]
    public void ApplyPreset(string Preset)
    {
        (Quality, Volume, VSync) = Preset switch
        {
            "low" => ("low", 30, false),
            "high" => ("high", 70, true),
            _ => ("ultra", 100, true),
        };
    }

    [Function(Bind)]
    public void Reset()
    {
        PlayerName = "Commander";
        Volume = 70;
        Quality = "high";
        Fullscreen = true;
        VSync = false;
        Difficulty = "normal";
        Health = 100;
    }

    // Only runs for what the page wrote, not for what a system or a command did.
    private void OnVolume() => Debug.Log($"[Showcase] Volume -> {Volume}");
}

[Reflect]
public sealed partial class UIShowcaseExampleSystem : CEntitySystem
{
    public TQuery<Write<UIShowcaseExample>> Pages = new();

    public override void Configure() => RequireUpdate(EUpdateStage.PrePhysics);

    public override void OnUpdate(SSystemContext Context)
    {
        float Time = (float)Context.Time;
        Pages.ForEach((FEntity Entity, Write<UIShowcaseExample> Page) =>
        {
            ref UIShowcaseExample Data = ref Page.Value;
            int Seconds = (int)Time;
            Data.Clock = $"{(Seconds / 60) % 60:00}:{Seconds % 60:00}";
            Data.Score = Seconds * 17;

            // Quantizing to what the eye can resolve costs one reflow per visible step instead of one per frame.
            Data.Ratio = MathF.Round(0.5f * (1.0f + MathF.Sin(Time * 0.7f)), 2);
            for (int Index = 0; Index < Data.Members.Count; ++Index)
            {
                PartyMemberExample Member = Data.Members[Index];
                Member.Health = (int)Mathf.Lerp(35.0f, 100.0f, 0.5f * (1.0f + MathF.Sin(Time + Index * 0.9f)));
            }
        });
    }
}
